# Handoff: replace the per-cell height lists with flat per-file buffers

Written for: an engineer who will plan and implement the change in lazuli, can build it, and can run it against a large test block.

## 1. Goal

Remove the many small, growing allocations that Lazuli makes while it reads a point file, so that a large block (31 files, 200 GB) runs at full speed even with the stock Windows heap, and so that peak memory drops. Planning is the first deliverable. Code comes after the plan is agreed.

## 2. The problem, in numbers

Test block: 31 NAIP-DAP LAZ files in Washington (200 GB), run with thread=31, exact-heights=true, and a 20 m cell size.

12-minute A/B on that block, thread=31, same code, sampled every 30 s:

| Minute | Stock heap: cores busy / MB read per 30 s / GB memory | mimalloc: cores busy / MB read per 30 s / GB memory |
|---|---|---|
| 1.5 | 29.6 / 3,089 / 18 | 29.9 / 3,325 / 19 |
| 4.5 | 17.6 / 2,188 / 24 | 29.9 / 3,333 / 26 |
| 8.6 | 9.6 / 1,168 / 27 | 29.5 / 3,155 / 34 |
| 11.6 | 8.1 / 1,025 / 30 | 29.6 / 3,116 / 39 |
| Total read | 46 GB | 79 GB |

The earlier full run on the stock heap fell to about 2 cores within hours and left 13 threads on 13 files for 589 minutes. The diagnostic GeoPackage (`lazuli_out\lazuli_diagnostics.gpkg`, table `las_files`) lists each file's status and start and end time. It showed all 31 files started together and 13 never completed.


## 3. Why it happens (from reading the code)

`PointMetricCalculator::addPoint` (`src/run/PointMetricCalculator.hpp`) does `d.heights.push_back(...)` for every canopy point, into a per-cell `std::vector<float>` held in a per-thread grid (`PointMetricHandler::_tlAllReturnPMC`). Each thread owns one file and holds all of that file's canopy heights until the file ends. A 12 km file has about 360,000 cells with thousands of points each, so a thread makes millions of growing vectors, and 31 threads do this at once. The stock Windows heap serializes these requests, so threads wait on each other and the wait grows with memory. A large block has more threads and more live vectors, so time per GB rises with block size.

mimalloc avoids the wait but does not remove the work: each vector still grows by doubling (about 14 allocations and copies per busy cell per file), and freeing millions of vectors at the end of a file is still work.

## 4. The design change to plan

### 4.1 Recommended first step: one flat array per file, sorted by cell once

Today: per point, find the cell, push the height onto that cell's own vector.

Proposed:
1. While reading a file, keep per-cell counters in plain arrays indexed by local cell (total returns, first returns, canopy returns, returns by return number). These need no allocation.
2. Append one record per canopy point, (local cell index as a 32-bit integer, height as a 32-bit float), to one large thread-local array that grows in big chunks. The per-batch size is already 100 MB in `LazuliController::lasThread`.
3. In `finishLasFile`, do a counting sort of that array by cell. Counting sort is linear: count points per cell, turn the counts into start offsets, place each height. The result is one contiguous slice of heights per cell, with no per-cell allocation.
4. For a cell that only this file covers (57% of cells in the test block), sort its slice in place and compute the results directly from the slice, as `computeResults` does now.
5. For a cell that other files also cover (43%), copy the slice into the shared per-cell store once, with the exact size reserved, instead of growing it point by point.

What to preserve exactly: the numbers. `computeResults` sorts heights before computing anything, so the order points arrive in does not matter. A correct change gives identical rasters; see section 6.

Points to settle in the plan:
- The first-returns-only buffer (`_tlFirstReturnPMC`) needs the same treatment. A second flat array, or a flag on each record, are the two options.
- Intensity and strata (`doIntensityGroup`, `doStrataGroup`) use the same pattern. The test block skips them, but they must keep working.
- Memory during accumulation: 8 bytes per canopy point (cell index plus height), against 4 bytes plus up to 2x growth slack today. After the sort, the cell indexes can be dropped. Work out the peak for a 1-billion-point file.
- Cell counting by bounding box (`_nLaz` in `prepareForRun`) delays finalizing cells until the last file whose box covers them finishes. Counting files that actually contain points in a cell would finalize sooner and free memory sooner. Decide whether this belongs in the same change.

### 4.2 Smaller options that can be combined with 5.1

- One mimalloc heap per file, destroyed in one call when the file ends (`mi_heap_destroy`), so freeing the file's data is one operation. Only needed if freeing is still slow after 5.1.
- A forced release of unused memory after each file (`mi_collect(true)`). mimalloc already returns freed memory to Windows after a 10 ms delay, and in the small test memory fell as files finished, so this is likely unnecessary.
- When `exact-heights=false`, heights are rounded to 2 cm steps (`roundingMultiplier`). A per-cell histogram of rounded heights would need memory proportional to the number of distinct heights, not the number of points. This changes nothing for `exact-heights=true`.

### 4.3 Larger option: tile and block processing, as FUSION2 does

FUSION2's `gridmetrics` batch mode (`src/tools/gridmetrics/gridmetrics.cpp`, `include/fusion/batch/TilePointSource.h`) divides the output into tiles (default 1000 x 1000 units) and groups neighboring tiles into blocks. Each input file is read about once per block, and its points are appended to a temporary split file per tile (`<tile name>_<input index>.pts`). Each tile then reads only its own split files, so memory is bounded by one tile and finishing a cell never waits on other files. FUSION2 keeps per-cell vectors too, but only inside one tile. A state file (`pipeline_state.csv`) lets a rerun skip finished tiles.

For Lazuli this would be a redesign of the point-metric handler. It gives bounded memory and resumable runs, at the cost of writing and rereading temporary files. Only 43% of cells in the test block span files, so most of the benefit is memory and restartability, not speed. Treat it as a second phase, after 5.1 proves out.

## 5. A second suspected bottleneck to measure after 5.1

`MultiBandMetricRaster` (`src/run/ProductHandler.hpp` and `.cpp`) has one write lock per output raster. `accumulateCell` takes it for every finished cell, and `flushPending` holds it while it sorts and writes every thread's queued cells. When many threads finish files at the same time, they queue behind that one lock. The 12-minute test ended before this phase, so it has not been measured. Add per-phase timers (the logger already has `beginVerboseBenchmarkTimer`, but verbose benchmarking is off and there is no command-line switch found for it) and run a block to completion before changing this.

## 6. How to test a change

Tools already in the repo (on `main`):
- `powershell/measure_lazuli_throughput.ps1`: launches a run (or attaches to a running one) and writes cores busy, MB read, memory, and thread count every N seconds. Use `-ExePath`, `-IniFile`, `-Label`, `-Minutes`, `-IntervalSeconds`, `-OutDir`. It stops only a process it launched.
- `r_scripts/compare_metric_rasters.R`: `Rscript r_scripts/compare_metric_rasters.R <a.tif> <b.tif>` compares every band cell by cell and stops with an error on any difference.

Test sequence:
1. Small block, run to completion with the old and new exe at thread=3: three files, 14 GB. Both finished in about 19 minutes. Outputs must be identical in `PointMetrics\ht_metrics.tif` (40 bands) and `cover_metrics.tif` (17 bands). The existing result is identical across 1,143,477 cells.
2. Same 12-minute full-block throughput test as section 2, with the stock heap (`-DLAZULI_USE_MIMALLOC=OFF`) and with mimalloc. The new code should hold about 30 busy cores on both. This is the proof that the allocation pattern, not only the allocator, is fixed.
3. One full run of the 31-file block to completion. Record elapsed time, peak memory, and the final raster comparison against the last good run of a smaller block of the same product.
4. Run once with intensity and strata turned on, and once with first returns on, so those paths are exercised.

Acceptance: identical rasters in test 1 and 4; the full block finishes; busy cores stay near the thread count for the whole read phase; peak memory is no higher than the current build.

