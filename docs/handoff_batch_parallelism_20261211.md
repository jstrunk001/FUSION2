# Handoff: make gridmetrics tiled mode keep every worker thread busy

Date: 2026-12-11. Code references are to FUSION2 master, commit 6b40f8a
(0.0.6 plus the ht_ rename), the build that was measured.

## Goal

In tiled (batch) mode, gridmetrics uses only a fraction of the threads it
is given. On a 36-file region it averaged about 5 busy cores with
`/threads:32`, where Lapis, computing the same 187 bands from the same
files, kept about 12 busy and finished about 3 times sooner. The goal is
for tiled mode to keep all requested threads busy while work remains,
with output unchanged.

## What was measured

Data: 36 NAIP3D LAZ files, 2,048 m square, 6.2 GB in all
(`C:\fusion_lapis_runoff\input\laz_region`), ground model
`C:\fusion_lapis_runoff\input\dtm\dtm_m.tif`, 20 m cells, 375,769 cells.
Both programs ran on the same workstation, with the files already in the
disk cache. One run of each program, plus one repeat of FUSION2.

| Program | Elapsed | Peak memory | CPU time | Average busy cores |
|---|---|---|---|---|
| FUSION2 gridmetrics (6b40f8a) | 289 s (a repeat: 253 s) | 4.3 GB | 1,384 s | about 5 |
| Lapis v0.9.20261211_111540 | 101 s | 9.7 to 10.3 GB | 1,176 s | about 12 |

FUSION2 command:

```
gridmetrics C:\fusion_lapis_runoff\input\laz_region /ground:C:\fusion_lapis_runoff\input\dtm\dtm_m.tif
  /outdir:<out> /cellsize:20 /minht:2 /strata:0.5,2,5,10,20,30 /intstrata:0.5,2,5,10,20,30
  /strataraster /tilesize:2040,2040 /buffer:50 /merge /threads:32
```

- Total CPU time is close (Lapis also computed the first-return bands),
  so the gap is how many threads are working, not the work per point.
- The 49 tiles finished in groups of 6 to 8 every 30 to 40 seconds
  (tile file times, seconds from start: 26 x8, 61-64 x8, 72-74, 92-102,
  124-126 x8, 137, 163-164 x7, 176-177, 192 x2, 203, 218 x2, 229, 241,
  252, 254, 266). The final merge of the tile rasters took about 20 s.
- The console reports: "Running tiles in 9 blocks; each input file shared
  by tiles in a block is read once per block."
- `/profile` printed no breakdown in tiled mode.
- Outputs agree: all 187 bands match Lapis within 1e-4 in every cell
  except one cell where a point sits at exactly 2.000 m. Any change here
  must keep the output identical.

Measurement scripts (in the Lapis repository,
`C:\Users\Jacob\Box\sync\coding\lapisJLS\r_scripts\`):
`compare_fusion2_region.qmd` runs both programs, records elapsed time,
peak memory and CPU time by polling the process, and compares every band.
Run outputs are in `C:\fusion_lapis_runoff\phase3_check\region\`.

## Cause

`BatchPipeline.cpp`, the loop after `//1. group tiles into blocks`
(about lines 193-250):

1. `GroupTilesIntoBlocks()` (`TilePointSource.cpp`, about line 162) makes
   blocks of about two file widths: `blockCols = max(2, ceil(2 x fileWidth
   / tileSize))`, the same for rows. With 2,048 m files and 2,040 m tiles
   that is 3 x 3 = 9 tiles at most; the 7 x 7 tiles fall into 9 blocks of
   1 to 9 tiles.
2. Blocks run one after another. For each block:
   - `SplitInputsForTiles()` reads every input file shared by two or more
     of the block's tiles once and writes one intermediate `.pts` file per
     tile (`_tile_points\`).
   - Only then do the worker threads start, and they take tiles from this
     block only. At most 9 tiles (often fewer) run at once, so most of the
     32 workers wait.
   - The split files are removed before the next block starts.
3. The splitting of one block and the tile work of another never overlap,
   and files on a block edge are decompressed again by the next block.

The blocking was added so a shared file is decompressed once rather than
once per tile (FusionTests tool issue F10); it saves CPU but caps
concurrency at the block size.

## How Lapis does it

`lapisJLS\src\run\LapisController.cpp` (`processFullArea`, `lasThread`)
and `src\run\PointMetricHandler.cpp`:

1. Each worker thread takes a whole input file, reads it once, and puts
   every point into a grid of cell accumulators sized to that file's
   extent and private to the thread (no locks in the per-point loop).
2. Before the run, Lapis counts how many files cover each cell.
3. When a file is finished, each of its cells has its count lowered by
   one. A cell covered by this file alone is computed straight from the
   thread's grid. A cell that other files also cover is moved into a
   shared grid under a per-cell lock; the file that brings its count to
   zero computes it.
4. Results go straight into the output rasters as cells finish. There are
   no intermediate point files, no buffers, and no merge step.

Every point is decompressed exactly once, and every thread has work while
files remain. The cost is memory: Lapis keeps each canopy return's height
until its cell is finished (9.7 GB peak here against FUSION2's 4.3 GB).

Lapis's limit is the reverse of FUSION2's: one thread per file, so a
single large file runs on one thread (Lapis ISSUE-011; on one 17-million-
point file Lapis took about 20 s and FUSION2 14 to 17 s).

One detail Lapis had to fix (Lapis ISSUE-015): a point exactly on a
file's right or bottom edge belongs to the cell past that edge when the
edge is also a cell edge, so the file's cell set must include that column
and row, or the point lands in the wrong cell or arrives after its cell
was finished.

## Options

1. **Smaller change: overlap and enlarge blocks.** Let workers take tiles
   from the next block while the current one finishes, and split the next
   block's files while the current block's tiles run. Or size blocks to at
   least the thread count. Keeps the split-file design and its memory use.
2. **Lapis-style, file-driven.** Workers take input files, not tiles;
   cells are accumulated per file and finished when their last covering
   file is done, as above. Tiles and `/buffer` are then needed only for
   the tools that work on a neighborhood (canopy models, tree tops), not
   for gridmetrics. Largest change, best scaling, more memory.
3. **Both directions.** Split a large file into point ranges read by
   several threads (Lapis's planned fix for ISSUE-011), so one big file
   also uses every thread.

## How to check a change

- **Output unchanged:** compare the merged output band by band with the
  6b40f8a output on the same region; every band must match exactly.
  `compare_fusion2_region.qmd` step 5 does this comparison.
- **Speed and memory:** at least 3 runs each with the files in the disk
  cache, at 8, 16, 32, and 64 threads, with tiles of 2,040 m and 2,048 m
  (aligned to the files), recording elapsed time, peak memory, and CPU
  time. Also run the single 17-million-point file
  (`C:\fusion_lapis_runoff\input\laz_tile\`) so the one-file case does not
  get slower.

## Working notes

Another session works in this repository (`master_worktree` and
`ht_worktree` under `%LOCALAPPDATA%\FUSION2_build\`). Start this work on
its own branch and worktree, and coordinate before changing shared files.
