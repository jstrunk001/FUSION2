# gridmetrics speed: height rounding, banded metrics, and the GPU

Branch `integer-heights`, December 2026. Builds: release (`master`), rounded
(height rounding only), and banded (height rounding plus banded metrics, the
current branch). Machine: two Intel Xeon Gold 6252 processors (96 logical
processors), one NVIDIA Quadro RTX 5000 (16 GB, PCIe 3.0 x16).

## 1. Summary

- `gridmetrics` on the current branch is 1.37 times faster than the release
  build on 12 NAIP-CHM tiles and 2.48 times faster on 2 NAIP3D DSM tiles
  (Table 1). On large NAIP-CHM tiles it needs 283 MB of memory at most,
  against 729 MB for the release build.
- Two separate changes produce this. **Height rounding** changes the heights
  the metrics are computed from, by at most 1 cm, and makes the metrics much
  cheaper to compute. **Banded metrics** change only the order of the work
  and produce output identical to the bit; they cut memory and save a little
  more time.
- The CUDA (GPU) versions of `gridmetrics` and `canopymodel` produced output
  identical to the CPU, and before rounding they sped up the metric step of
  large NAIP-CHM tiles 2.2 to 2.9 times. Height rounding removed the step
  the GPU was accelerating, after which the GPU build was no faster than the
  CPU build. The GPU code was removed from the main build and kept on the
  `gpu-cuda` branch.
- Decompressing the NAIP-CHM tiles (DEFLATE) takes about 1.0 s of a 5.05 s
  run on a large tile (20%). GPU decompression could remove at most that
  part on its own. A GPU is more likely to pay off only if decompression,
  binning, and metrics all run on it together, and only for many tiles
  processed at once, if the disk can deliver the data fast enough. That has
  not been measured yet (Section 6).

## 2. Rounding and banding: what each one does

The two changes are independent. Rounding changes *what* is computed;
banding changes *when* it is computed and how long the data are kept.

### Height rounding (default; `/zexact` turns it off)

Every height is moved to the middle of its 2 cm step (coordinate systems in
meters) or 1/16 ft step (in feet) before metrics are computed. A height of
12.347 m becomes 12.35 m; any height from 12.34 m up to, but not including,
12.36 m becomes 12.35 m. No height moves by more than 1 cm.

Why this is faster: to compute percentiles, the median, and the L-moments,
each cell's heights have to be put in order. In general that means a
comparison sort, which costs more than linear time per cell. Once the
heights are whole numbers of steps, the program can instead count how many
heights fall on each step and read the order straight off the counts (a
counting sort), like sorting coins by dropping each into the slot for its
value rather than comparing coins with one another. On NAIP-CHM this cut
the metric step from 20.3 s to 7.4 s for 12 tiles (Table 1).

What changes in the output: the height statistics move by less than half a
step, and the shape statistics (skewness, kurtosis, L-moment ratios) change
slightly (Table 2). The mode, cover, density, and count bands do not change.
Rounding to the *middle* of a step, rather than to the nearest step, is what
keeps `elev_mode` unchanged: its 0.5 unit bins are a whole number of steps
wide, so every height stays in its original bin.

A `<name>_gridmetrics_meta.json` file beside each output records the rule,
the step, and how to turn it off.

### Banded metrics (always on; output unchanged)

`gridmetrics` reads a raster from top to bottom and drops each pixel's
height into the list of the output cell it falls in. In the release build,
every cell's list was kept until the whole tile had been read, and only
then were the metrics computed. For a large NAIP-CHM tile that is about
107 million heights held at once.

With banding, as soon as the reading has moved past the last raster row of
a row of output cells, those cells cannot receive any more heights, so
their metrics are computed right away and their lists freed. At any moment
only about one row of output cells is held in memory. The heights and the
arithmetic are the same, so the output is identical to the bit: all 1,596
band comparisons in the benchmark matched exactly, with and without
`/zexact`.

Effect: peak memory on large NAIP-CHM tiles fell from 729 MB to 283 MB and
on the larger DSM tile from 1,237 MB to 806 MB. Binning also became faster
(about 18% on the large NAIP-CHM tiles), most likely because a smaller
working set stays in the processor's cache. On small tiles peak memory rose
by about 8 MB, the cost of the bookkeeping for completed rows.

### The two together

Table 1: Summed time over the tiles of each dataset (median of 3 repeats per
tile, from the program's own stage timings) and peak memory per process.
Speed-up is against the release build.

| Dataset | Build | Time | Speed-up | Median peak memory | Largest peak memory |
|---|---|---|---|---|---|
| NAIP-CHM, 12 tiles | release | 49.6 s | 1.00 | 272 MB | 729 MB |
| | rounded | 38.2 s | 1.30 | 272 MB | 729 MB |
| | banded (current) | 36.1 s | 1.37 | 263 MB | 283 MB |
| | banded with `/zexact` | 48.7 s | 1.02 | 264 MB | 283 MB |
| NAIP3D DSM, 2 tiles | release | 21.4 s | 1.00 | 1,015 MB | 1,237 MB |
| | rounded | 12.2 s | 1.76 | 1,015 MB | 1,237 MB |
| | banded (current) | 8.6 s | 2.48 | 803 MB | 806 MB |
| | banded with `/zexact` | 13.0 s | 1.65 | 803 MB | 806 MB |

The DSM speed-up is larger because those runs also look up a ground height
for every pixel; the branch replaced the general lookup with one that
precomputes the interpolation weights once per raster row and column. That
gain remains under `/zexact`.

For many tiles run in parallel, memory per process sets how many processes
fit on the machine: 96 processes at 729 MB need about 70 GB, at 283 MB
about 27 GB.

Table 2: Bands most changed by rounding, compared cell by cell with
unrounded output (12 NAIP-CHM tiles, 2 NAIP3D DSM tiles, 1 NAIP3D point
cloud). "Change as % of spread" is the mean absolute change divided by the
standard deviation of the band across cells.

| Dataset | Band | Cells changed | Change as % of spread | Correlation |
|---|---|---|---|---|
| NAIP-CHM | `elev_l_kurtosis` | 39.6% | 0.60% | 0.9885 |
| NAIP-CHM | `elev_l_skewness` | 39.7% | 0.40% | 0.9957 |
| NAIP3D DSM | `elev_l_kurtosis` | 50.3% | 0.31% | 0.9969 |
| NAIP3D point cloud | `elev_l_kurtosis` | 14.4% | 0.83% | 0.9904 |
| all three | `elev_mode`, cover, density, counts | 0% | 0 | 1 |

Full table: `tests/R/output/integer_heights_output_changes.csv/`.

## 3. GPU findings

### What was built and tested

- A static CUDA 13.5 build targeting the Quadro RTX 5000.
- `gridmetrics /gpu` sorted every cell's heights on the GPU (the step that
  dominated the metric time before rounding). `canopymodel /gpu` found the
  highest point in each cell and applied the smoothing filter on the GPU.
- Testing found and fixed several GPU bugs (a sign error in the ground
  lookup, a float comparison in the highest-point search, and a difference
  in summation order in smoothing). After the fixes the GPU output matched
  the CPU exactly in all 11 comparisons, including a 126.9 million cell
  canopy model.

### Speed

Table 3: GPU against CPU, before height rounding (release build, one
process at a time; ratio above 1 means the GPU was faster).

| Tool and input | CPU | GPU | Ratio |
|---|---|---|---|
| `canopymodel`, NAIP3D point cloud, no smoothing | 79.5 s | 68.4 s | 1.16 |
| `canopymodel`, NAIP3D point cloud, 3x3 smoothing | 87.0 s | 72.8 s | 1.20 |
| `gridmetrics`, 3 NAIP3D DSM tiles | 8.7 to 22.1 s | 7.9 to 17.0 s | 1.08 to 1.30 |
| `gridmetrics`, 7 smaller NAIP-CHM tiles (16 to 80 MB) | 3.1 to 8.1 s | 4.1 to 11.0 s | 0.63 to 1.18 |
| `gridmetrics`, 5 large NAIP-CHM tiles (120 to 210 MB) | 8.9 to 9.7 s | 5.7 to 6.3 s | 1.40 to 1.63 |

- The GPU was slower on 4 of the 7 smaller tiles: starting the GPU and
  moving data to it costs a fixed amount of time per run, which a small
  tile cannot win back.
- On large tiles the metric step ran 2.2 to 2.9 times faster on the GPU,
  but read and binning, which stayed on the CPU, were unchanged.
- For `canopymodel` on point clouds, most of the 80 s is reading and
  decompressing the LAZ file, which the GPU did not touch.

### After height rounding

Rounding replaced the comparison sort with counting, which the CPU does in
about the time the GPU took. Summed over the 12 NAIP-CHM tiles, the
rounded build took 43.2 s on the CPU and 43.5 s with `/gpu`; on the DSM
tiles, 13.3 s and 13.4 s; on the point cloud, 51.7 s and 53.3 s. Every
part of the run the GPU sped up was now already cheap on the CPU.

### Decision

The GPU build added a CUDA installation, a larger and more complex build,
and a lock in `pipeline` that let only one GPU stage run at a time, for no
gain. The CUDA code, the `/gpu` options, the CMake CUDA section, and the
CUDA detection in `build.ps1` were removed from the main build, which is
now MSVC with vcpkg static libraries, CPU only. Everything is kept on the
`gpu-cuda` branch (commit `77bbc82`, the release build with all GPU fixes).

### Comparison with the Julia GPU investigation

The Julia investigation reported a 119 times GPU speed-up, measured against
R and `terra` at about 2 million pixels per second. Its GPU production path
ran at 24.4 million pixels per second. The current `gridmetrics` processes
the large NAIP-CHM tile above (107.5 million pixels) in 5.05 s on one
processor thread, including reading and decompression: 21 million pixels
per second, or 27 million per second without decompression. Most of the
Julia speed-up came from a slow starting point; against a fast CPU program
there was little left for the GPU to remove.

## 4. Where the time goes now

Table 4: Stage times of the banded build on one large NAIP-CHM tile
(m_4709002_se_15, 107.5 million pixels, 3 repeats, file already in the
operating system's cache).

| Stage | DEFLATE tile (as stored) | Same tile, uncompressed |
|---|---|---|
| Read and decompression | 1.16 to 1.20 s | 0.19 to 0.20 s |
| Binning (pixels into cells) | 1.79 to 1.85 s | 1.80 to 1.86 s |
| Metrics | 1.75 to 1.78 s | 1.74 to 1.79 s |
| Total | 4.98 to 5.11 s | 4.01 to 4.13 s |

- Decompression costs about 1.0 s, 20% of the run.
- These tiles barely compress: 215 MB of 16-bit heights are stored in
  197 MB, because DEFLATE without a predictor finds little to remove in
  noisy centimeter heights. Most of the decompression work buys almost no
  saving on disk.
- The NAIP3D DSM tiles are stored uncompressed, so there is nothing to
  decompress there.
- For point clouds, reading and decompressing LAZ is about 45 s of the 52 s
  `gridmetrics` run, and rounding, banding, and the GPU all leave it
  untouched.

## 5. Implications of banding for a GPU

1. **Constant, small GPU memory per process.** The old GPU path needed the
   whole tile's heights on the GPU at once (hundreds of MB per process),
   which is why `pipeline` had to let only one process use the GPU at a
   time. With banding, one band of rows at a time is enough, so many
   processes could use the GPU together within its 16 GB.
2. **A natural unit for overlapping work.** While the CPU bins band k, the
   GPU could compute the metrics of band k - 1, so the metric time (about a
   third of a run) is hidden. The CPU could do the same overlap with a
   second thread, however, so this only helps the time of one file, not the
   number of files per hour once every processor is busy.
3. **Rounding helps more than banding.** Rounded heights are small whole
   numbers, so each cell's metrics come from a count per step. Counting
   with many threads is the kind of work GPUs do well, and 16-bit steps
   halve the data sent to the GPU. A GPU path built around counts would be
   simpler than the sort-based one that was removed.
4. **Banding makes the CPU path cheaper to run in parallel**, which raises
   the bar for a GPU: about 280 MB per process lets all 96 processors run
   `gridmetrics` at once within about 27 GB.

## 6. Would GPU decompression help?

On its own, not much. Even if decompression were free and instant, the
large tile would drop from 5.05 s to about 4.05 s (1.25 times faster), and
the GPU would still have to receive the compressed data and return the
heights. Two cheaper CPU options target the same 1.0 s:

- **Build GDAL with libdeflate.** Our vcpkg GDAL decompresses with plain
  zlib (no libdeflate, no zstd in `x64-windows-static`). libdeflate is
  generally reported to decode DEFLATE substantially faster than zlib; it
  needs a test here before any number is claimed.
- **Store the rasters differently** if the same tiles are processed
  repeatedly (for example uncompressed, or zstd or DEFLATE with a
  predictor). This is outside FUSION2's control for data from others.

A GPU becomes worth testing again only as a **full raster path**:
compressed tiles are sent to the GPU, decompressed there (NVIDIA's nvCOMP
library decodes DEFLATE), binned, counted per step, and turned into
metrics, with only the small output grid returned. The CPU would then do
little more than read files. That only helps if many tiles are processed
at once and the CPU, not the disk, is what limits the number of tiles per
hour. A rough check: 48 processes each reading a 197 MB tile every 5 s
already need about 1.9 GB/s from disk; making each tile four times faster
would need about 7.6 GB/s.

## 7. Recommended next steps

1. **Measure throughput with many tiles at once, before any more GPU
   work.** Run `pipeline` over a few hundred NAIP-CHM tiles with 12, 24,
   48, and 96 workers, and record tiles per hour, disk read rate, and
   processor use. All the timings in this report are for one file at a
   time. The production workload is hundreds to thousands of files at
   once, and this test shows whether the processors or the disk set the
   limit.
2. **Test GDAL with libdeflate** (a build change only) and measure the read
   stage on the tile of Table 4.
3. **Only if step 1 shows the processors are the limit**, prototype the
   full raster path of Section 6 on the `gpu-cuda` branch, feeding one GPU
   from many workers, and compare tiles per hour, not seconds per tile.
4. **Point clouds:** LAZ decompression dominates; neither rounding nor a
   GPU changes it.

## 8. Limitations

- All timings are for one process at a time on a machine also running
  other work. Medians of 3 repeats reduce, but do not remove, that noise;
  individual runs varied by up to 3 s from delays in starting and ending
  processes, which is why the tables use the program's own stage timings.
- The read-stage comparison in Table 4 used a file already in the
  operating system's cache. Reads from the K: drive without the cache take
  longer and would make decompression a smaller part of the total.
- The GPU tests used one card (Quadro RTX 5000, PCIe 3.0). A newer card
  would run the metric step faster but would not change the conclusion
  after rounding, since the step it accelerated is now cheap on the CPU.
- The rounding characterization covers 12 NAIP-CHM tiles, 2 DSM tiles, and
  1 point cloud, all from 2023: NAIP-CHM tiles near 47 degrees north
  (Washington to Minnesota) and NAIP3D tiles from Washington.
- The libdeflate and GPU decompression gains in Section 6 are estimates,
  not measurements.

## Sources

- Benchmarks: `tests/R/integer_heights_banding.qmd`,
  `tests/R/integer_heights_speedup.qmd`, `tests/R/gpu_speedup_naipchm.qmd`,
  `tests/R/gpu_vs_cpu_naip_check.qmd`.
- Result tables: `tests/R/output/` (the `integer_heights_*`, `gpu_*`
  folders, each managed by `RForInvt::file_version()`).
- GPU code: branch `gpu-cuda`.
