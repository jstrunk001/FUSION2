# Plan: flat per-file height buffers for Lazuli point metrics

Status: carried out in December 2026. Measured results are in `docs/performance_notes.md`; the memory figures below are the estimates made beforehand.

## 1. Summary

While it reads a point file, Lazuli keeps a separate growing list of canopy heights for every 20 m cell. With 31 threads this means millions of lists, each copied to a larger space many times as it grows. This plan replaces them with a few large blocks of heights per file, each already grouped by cell.

Three findings shape the plan:

1. **The layout in the design note would raise peak memory, not lower it.** It stores 8 bytes per height (cell number plus height) for the whole file, then needs a second array to sort into. For the test block that is about 117 to 167 GB, against about 80 GB for the current release. This plan groups heights in batches of 8 million, so only one batch per thread carries cell numbers. The estimate is about 71 GB.
2. **The hang at 31 threads happened mostly after reading had finished.** The process spent hours on about one core with no output. That was on the standard Windows memory allocator. No record was found of a complete 31-thread run of this block with mimalloc, the faster allocator now built into releases. The current release may already finish. The first step is therefore one full run of the current release.
3. **The test data are still here.** The 30 files in `G:\naip_cache\dbg044\D_all_but_tiny\las` and the one file in `G:\naip_cache\dbg044\A_tiny\las` are the full 31-file block (28.4 billion points). Only the ground model must be rebuilt.

Decisions needed are in Section 8.

## 2. What was measured

| Quantity | Value | Source |
|---|---|---|
| Points in the 31 files | 28.4 billion | LAZ headers |
| Largest file | 1.13 billion points | LAZ headers |
| Points inside the 50 km block | 19.3 billion | Finished block raster |
| Canopy returns inside the block | 12.5 billion (65%) | Finished block raster |
| Most canopy returns in one cell | 10,733 | Finished block raster |
| Memory, current code with mimalloc, 31 threads | 17.9 GB at 1 minute, 40.5 GB at 12.1 minutes | 2026-12-14 throughput run |
| Highest memory seen, earlier build on the standard allocator | 66.8 GB, run not finished | Slow-tail note |

The 12.1-minute run had read about 80 GB of the 203 GB. Memory grew by about 0.31 GB for each GB read, so a full run would reach roughly 80 GB. This is a straight-line projection from one run.

## 3. Design

### 3.1 While reading a file

Each thread keeps the following for its current file:

- **Counts per cell** in one plain array: all returns, first returns, canopy returns, and returns by return number. The array is allocated once per file.
- **A batch buffer** of up to 8 million records. Each record holds a cell number (4 bytes) and a height (4 bytes), so the buffer is 64 MB.
- **Finished batches.** When the buffer is full, its heights are grouped by cell with a counting sort: count the heights in each cell, turn the counts into start positions, and copy each height to its place. The batch keeps only the heights (4 bytes each) and one start position per cell. The buffer is then reused.

A 1-billion-point file with 65% canopy returns makes about 80 batches. That is roughly 80 large allocations instead of several million small ones.

### 3.2 When a file is finished

1. **Cells that no other file is still waiting to add to.** Copy the cell's heights from each batch into one reusable work array, add any heights left by earlier files, then sort and compute as today.
2. **Cells that other files still cover.** Allocate one array of the exact size per cell. Fill these arrays one batch at a time, and free each batch as soon as it has been copied. Without this ordering, 31 files finishing together could briefly hold about 20 GB of duplicate heights.
3. **Hand over the shared cells.** Attach each array to the shared grid under the cell's lock and lower the count of files still to come. If this file turned out to be the last, compute the cell.

The metrics are computed after the lock is released. Today the lock is held during the computation. This is safe because the last file is the only remaining user of the cell.

### 3.3 Other settings that must keep working

| Setting | Handling |
|---|---|
| First returns | A second set of counts and batches, used only when first-return output is on |
| Intensity | A matching array of 2-byte values in each batch, using the same start positions |
| Strata | One array of running statistics per file, sized cells x strata, allocated only when strata are on |
| Rounded heights | Rounded on arrival as today, then ordered by the existing `sortRoundedHeights` |
| Older one-file-per-metric layout | No change; it reads the computed results |

## 4. Files and functions that change

| File | Change |
|---|---|
| `src/run/FileCellAccumulator.hpp`, `.cpp` (new) | Counts, batch buffer, grouping by cell, reading back one cell, and releasing batches |
| `src/run/PointMetricCalculator.hpp`, `.cpp` | `computeResults` takes counts and heights from the caller. `addPoint` stays as the simple version that the tests compare against. The shared grid holds a short list of exact-size arrays per cell |
| `src/run/PointMetricHandler.hpp`, `.cpp` | `_ensureLocalBuffers`, `_resetLocalBuffers`, `_assignPointsToCalculators`, `_processPMCCell`, and `finishLasFile` use the new class |
| `src/test/FileCellAccumulatorTest.cpp` (new) | Tests listed in Section 7 |
| `docs/performance_notes.md`, `docs/roadmap.md`, `CHANGELOG.md` | Results, once measured |

`FusionPointStats`, which holds the formulas that match FUSION2, does not change. Neither do the raster writer or the LAZ reader. CMake finds new source files by itself, but the build folder must be reconfigured once.

One small correction is included. The current code recognizes a new file by its extent. If a file fails partway and the next file on that thread has the same extent, the old points stay in the buffer. The new code uses the file's index instead.

## 5. Memory

Estimated peak for the 31-file block with 31 threads, when nearly all files are in memory together:

| Part | Current release | Design note layout | This plan |
|---|---|---|---|
| Read buffers, ground models, program | 17 GB | 17 GB | 17 GB |
| Canopy heights (12.5 billion) | 63 GB | 100 GB | 50 GB |
| Start positions and batch buffers | none | none | 4 GB |
| Second array while sorting | none | 0 to 50 GB | none |
| **Total** | **about 80 GB** | **about 117 to 167 GB** | **about 71 GB** |

- These are estimates, with 12.5 billion heights assumed. Heights outside the block that still pass the filters would raise every column. The workstation has 256 GB.
- The expected saving is modest, about 10%. The larger gain is far fewer allocations and copies.
- Memory is not capped. Exact heights cost 4 bytes per canopy return until the last file covering a cell is done. A firm cap needs tile processing, which stays a separate later project.
- For one 1-billion-point file: about 2.8 GB under this plan, against 7.8 GB at the peak of the design note layout.

## 6. Keeping the output identical

- Heights are sorted before any statistic is computed, so arrival order and batch boundaries cannot change a height, cover, or intensity band.
- Counts are whole numbers and add up the same in any order.
- **Strata are the exception, today as well as after the change.** In a cell covered by several files, the mean and standard deviation of a stratum are combined in the order the files finish. The last digit could differ between two runs of the same program. The strata test therefore first compares the current release with itself.

## 7. Work and test sequence

Each numbered step ends with a commit. Work is done in a separate worktree, with build and output folders on D:, because C: has only 10 GB free.

1. **Rebuild the ground model** for the 31 files: reproject `dtm20240422.img` to EPSG:5070 at 2 m with a 2 km buffer. The source elevations are in US survey **feet**, so multiply by 1200/3937 to get **meters**, which the run settings expect (`dem-units=m`). Compare it with the existing 3-file ground model where they overlap.
2. **Run the current release on the full block at 31 threads**, recording cores busy, memory, and data read. This gives the reference rasters and the peak memory to beat. At the measured read rate, reading takes about 32 minutes. The finishing time is unknown. If the run falls to about one core, record what the threads are waiting on before stopping it.
3. **Write the new class and its unit tests.** Random points go through both the new class and `addPoint`, and every result must match exactly. Cases: one batch, many batches, a batch that ends exactly at its limit, empty cells, no canopy returns, first returns, intensity, strata, rounded and exact heights, and a cell built from three files.
4. **Connect it to the handler** and run all existing unit tests.
5. **Compare small runs** on the 3-file, 14 GB set in `G:\naip_cache\heap_ab_small`, old against new: the standard settings; intensity and strata on; first returns on; rounded heights. Earlier runs took about 20 minutes at 3 threads. The runs are independent, so they can go at the same time.
6. **Run the 12-minute speed test** on the full block at 31 threads, once with mimalloc and once with the standard allocator.
7. **Run the full block to the end** at 31 threads and compare with step 2.

### Conditions for success

| Check | Must show |
|---|---|
| Unit tests | All pass |
| Small runs | Height, cover, intensity, and first-return rasters identical in every cell; strata no more different than the current release is from itself |
| Speed test | About 30 cores busy with both allocators |
| Full block | Finishes at 31 threads, with height and cover rasters identical to step 2 and lower peak memory than step 2 |

If the current release does not finish step 2, the reference is a run of the same release at 15 threads, the setting now used for this block.

### If the new code still slows down at the end

The next suspect is the raster writer. Every finished cell waits for a single lock per output file, and that lock is also held while results are written to disk. Step 7 records time spent in the finishing phase so this can be confirmed before anything is changed.

## 8. Decisions needed

1. **Use the batch layout** in Section 3 instead of the design note's single array per file? Recommended, because the single array would raise peak memory.
2. **Run the current release on the full block first?** Recommended. If it finishes, the thread limit of 15 could be raised without waiting for this change, and the case for the change rests on memory and copying alone.
3. **Fix the skipped-file defect separately?** When a file has no usable points, or cannot be read, Lazuli never lowers the file count for its cells. Any cell it has in common with another file is then left as NoData without a warning. This block has such a file (`Point_Cloud_1530960000_5340000.laz`), but its cells lie about 3.7 km from the nearest data, so nothing was lost here. Other blocks could be affected. Recommended as its own change after this one, because it can alter output and would blur the comparison.

## 9. Limits of this plan

- The memory figures are projections from one 12-minute run and one finished raster.
- The cause of the one-core slowdown has not been shown. The standard allocator is the leading explanation, not a proven one.
- Each speed measurement is a single run, so small differences between builds should not be read as real.
