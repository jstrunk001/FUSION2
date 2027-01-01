# Performance notes

Measurements and findings from profiling Lazuli on large projects. The numbers come from runs on a 44-core workstation (single socket, one memory domain) and are repeated here with their conditions so they can be reproduced with `tools/measure_lazuli_throughput.ps1`.

## Where time goes

- **One thread reads each LAS file.** On a 17-million-point tile, a grid-metric run took 20 to 23 seconds at 1 to 96 threads. One run split as: setup 3.7 s, reading points 18.2 s on one thread, tile phase 0.1 s, finalizing and writing rasters 3.7 s.
- **The point pass runs even when no product needs points.** A topography-only run still spent 14.7 s reading every point.
- **Reading dominates.** After the lock-contention fix below, about 89% of point-phase time is `getPoints`: LAZ decompression, coordinate transform, and ground-model interpolation.

## Memory allocation and large blocks

- Canopy heights of the file a thread is reading are held in batches of 8 million, each grouped by cell, instead of one growing list per cell (`src/run/FileCellAccumulator.hpp`). A cell is computed from its piece of each batch. Only the heights of cells that other files still cover outlast the file.
- **Full 31-file block** (x-0001600_y+0002950, 28.4 billion points, 205 GB, 31 threads, exact heights, 20 m cells, mimalloc), one run of each program with five 3-file runs going on alongside:

| | Per-cell lists (1.0.20261226_235009) | Batches |
|---|---|---|
| Height and cover rasters | reference | identical, 57 bands x 10,695,782 cells |
| Highest memory sampled (every 30 s) | 63.7 GB | 58.8 GB |

  The run times, 47.6 and 37.5 minutes, are not comparable: programs were also being compiled during the first run.
- **Reading speed is the same with mimalloc.** In three 5-minute runs of each program on that block, with nothing else running, per-cell lists read 34.0 to 36.7 GB (mean 35.0) and batches read 33.8 to 36.5 GB (mean 35.0). Both kept 29.9 cores busy.
- **Batches do not depend on the allocator.** On the standard Windows allocator, batches kept 29.9 cores busy for 12 minutes and read 78 GB. Per-cell lists on that allocator fell from about 30 to about 8 busy cores and read 46 GB in the same time (an earlier build, 2026-12-14).
- On the 3-file set, all height, cover, intensity, strata, first-return, and rounded-height rasters were identical between the two programs.
- At the end of a file, computing its cells took a median of 25 seconds and writing them at most 0.3 seconds, so the one lock per output raster is not a bottleneck.

## Reading LAZ files from disk

- **Disk reads do not limit a 15-thread run on the G: SSD**, even when the files are not in memory. On 15 LAZ files (108 GB) from block x-0001600_y+0002950, read cold at 15 threads, the run kept 14.7 of 15 cores busy and read about 71 MB/s (4.3 GB/min) while every thread was working. It finished in 29.8 minutes. The same build on another 15-file group already in memory took 31.3 minutes, so having the files in memory did not help either. Processing speed sets the pace, not the drive.
- **The drive is far faster than the run needs.** Plain sequential reads of an unread LAZ file on G: (a Samsung 870 SSD behind the RAID controller) reached 392 MB/s with 4 KB requests and 492 MB/s with 4 MB requests, because Windows reads ahead on sequential access.
- **Point data are read through a 4 MB buffer.** `LasIO` reads the header and VLRs with the default stream buffer and reopens the file with a 4 MB buffer before the first point is read, so header-only scans keep their small reads. On G: this changed little: a matched 15-file group (107 GB, cold) finished in 28.7 minutes with all 15 cores busy, and its height and cover rasters were identical, cell for cell, to the earlier build's on the same 15 files. The larger requests are meant for inputs where each request has a fixed delay or a disk seek: a network share, a USB disk, or a hard-disk array read by many threads at once.

## Changes already made

- **Point-metric accumulation.** Each thread finalizes the cells only its file covers directly from its own buffer and merges only the cells that span files into the shared grid. Accumulation time at 25 threads fell about 8.7 times, scaling from 1 to 25 threads fell from 7.2 times to 2.6 times, and all height and stratum rasters were byte-identical to the earlier output and across thread counts.
- **Solar radiation index.** The latitude used by the solar radiation index is computed once per raster row instead of once per cell. Along a row it varies only by the small meridian-convergence drift of a projected coordinate system.
- **Topographic metrics** are computed on several threads, one metric per thread.
- **File scanning.** LAS headers are scanned in parallel.

## Measuring

`tools/measure_lazuli_throughput.ps1` launches a run (or watches one already running) and writes cores busy, MB read, memory, and thread count to a CSV at a fixed interval. `R/compare_metric_rasters.R` confirms two runs wrote identical rasters.
