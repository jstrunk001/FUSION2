# Plan: national-scale runs and closer alignment of FUSION2 and Lazuli

2026-12-31. Starting points: FUSION2 `eff8f79` (0.0.8) and Lazuli `e0f24fc` (1.0.20261231_191236).

## 1. Goal

- A run that fails can always be resumed, and a resumed run never mixes results from different settings or inputs.
- Damaged input is reported, never silently accepted.
- Project size is limited by disk, not memory.
- Lazuli can set up, start, watch, stop, and resume FUSION2 pipelines.
- Both programs describe their progress in the same files.

## 2. Design

**FUSION2 is the processing engine and Lazuli is the front end.** Lazuli starts `pipeline.exe` as a separate program and reads its progress from the files in `run_folder_format.md`. A crash in one does not take down the other, Lazuli can be closed and reopened during a run, and runs started from a script can be watched too.

**Lazuli keeps its own engine, run in blocks.** Its file-driven reading is fast, and it has products FUSION2 lacks. Each block runs as a separate Lazuli process on the shared project grid, so memory is limited by the block and a crash costs one block.

**Outputs are tiled GeoTIFFs under a VRT.** A VRT is a small text file that presents many tiles as one raster. It can be rebuilt in seconds and never has to be rewritten when a block is redone. Cloud-optimized GeoTIFF (COG) is an option for tiles that will be read from cloud storage; a local run gains little from it. A national merged file stays optional.

## 3. Work packages

Each package has its own branch and worktree, and merges into `feature/national-scale` in its repository.

| Package | Branch | Work |
|---|---|---|
| F1 FUSION2 run control | `national/run-control` | Settings and input keys, append-only state, `no_data` status, fixed tile names, plan-only mode, stop request, coordinate system conversion in `pipeline` |
| F2 FUSION2 input and output | `national/input-output` | Damaged-file detection in every tool, exit codes, BigTIFF, COG option |
| L1 Lazuli block runs | `national/block-runs` | Exit codes, block mode with resume, VRT over blocks, failed status, file map while reading, vertical units per file |
| L2 Lazuli pipeline front end | `national/pipeline-front-end` | Pipeline tab: build a stage chain, start, stop, resume, retry, progress map |

### File ownership

Two agents never edit the same file, apart from adding entries to build lists and changelogs.

- **F1:** `pipeline.cpp`, `PipelineState.*`, `BatchPipeline.*`, `StageRegistry.*`, `ProcessRunner.*`.
- **F2:** `LASPointCloud.*`, `TilePointSource.*`, `GDALRaster.*`, `gridmetrics.cpp`, and every other tool.
- **L1:** everything under `src/run`, `src/gis`, `src/utils`, and existing parameters; `Lazuli.cpp`, `Lazuli.hpp`; in `LazuliGui.hpp` only the map drawing of file outlines.
- **L2:** new files for the pipeline tab, and in `LazuliGui.hpp` only the tab bar and members the tab needs.

## 4. Tests

| Package | Must pass |
|---|---|
| F1 | Force-stop then rerun: finished tiles kept, final rasters identical to an uninterrupted run. Changed setting: stops and names the setting. Added input file: only tiles it touches are redone. Cut-off last state line: read correctly. Empty tile: `no_data`, exit code 0. Mixed coordinate systems: matches a run on converted input |
| F2 | Half-length LAZ and a non-LAZ file: named, exit code 2, listed with point counts. Undamaged input: output identical to 0.0.8 |
| L1 | Blocks against one whole run: metric rasters identical cell for cell. Force-stop then resume: same result. Earlier outputs survive a resume. Exit codes correct. Mixed feet and meters: heights agree with single-unit runs |
| L2 | State reader against sample run folders, including cut-off and crashed ones. Command building, with spaces in paths. Start, stop, and resume against a stand-in program, then the real `pipeline.exe` after merging |

Existing unit tests in both programs must still pass.

## 5. What each program is missing

| Function | FUSION2 | Lazuli |
|---|---|---|
| Graphical interface, progress map | No | Yes |
| PDF run report, acquisition quality report, flightlines | No | Yes |
| Polygon area-of-interest mask for a whole run | No (only `clipdata` and `cloudmetrics` take polygons) | Yes |
| Curvature, topographic position, ruggedness, solar radiation | No (slope and aspect only) | Yes |
| Ground filter from unclassified points | Yes | No |
| Clip, filter, and thin point files | Yes | No |
| Metrics per plot polygon | Yes | No |
| Surface area, roughness, cut and fill volume | Yes | No |
| Return counts by height layer as a separate tool | Yes | Strata metrics only |
| CSV or SQLite tables of gridded metrics | Yes | No |
| Chaining tools, resume | Yes | No |
| Coordinate conversion | `gridmetrics`, `cloudmetrics` only | Yes |
| Mixed vertical units | `gridmetrics`, `cloudmetrics` | No |
| Ground model from vendor-classified ground points | No | No |
| Reading from cloud storage | No | No |
| Point clouds for each segmented tree | No | No |
| Linux build | No | No |

Lazuli reaches most of its missing functions through the pipeline front end, so they are not rewritten.

## 6. Later work

1. A FUSION2 tool that builds a ground model from class 2 points. The national plan needs it most.
2. Linux build of FUSION2, then reading Entwine and COPC data from cloud storage.
3. Lazuli's extra terrain metrics in `topometrics`, and a run report for `pipeline`.
4. One shared metric library compiled into both programs, replacing the copied height statistics.
5. File-driven reading inside `pipeline` for chains that only need `gridmetrics`, to avoid writing a clip for each tile.
6. A work list above both programs for many acquisitions and several computers.

## 7. Limits of this plan

- Tests use small areas. A multi-state trial is still needed before a national run.
- Block runs read a file again for each block it touches, which costs time at block edges.
- Tree crowns that cross block edges need matching rules. L1 stops with a clear message if they cannot be made correct.
- Another Lazuli branch (`perf/sparse-metric-files`) changes how metric files are created in `ProductHandler.cpp`. It should be merged first or reconciled at merge.
