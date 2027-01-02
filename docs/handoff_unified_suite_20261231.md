# Handoff: joining FUSION2 and Lazuli into one program for national-scale runs

Written 2026-12-31, about 21:45. For the next agent working on this, with no memory of the earlier work.

## Status on 2027-01-02

Steps 1 to 7 of Section 7 are done and pushed on `feature/unified-lazuli`. Sections 3 to 5 describe the state on 2026-12-31. The next work is step 8.

**Settled from Section 6:** item 1 (rumple, in this repository's `lazuli/`), item 2 (tile grids), item 3 (rasters are created with large-file support), item 5 (the test expected unrounded heights; the tool was right), and item 6 (an error while splitting a file fails only the tiles that need it).

**Still open from Section 6:** items 4, 7, 8, and 9.

**Also open:**

1. Lazuli block runs (`--block-size`) refuse trees, the quality report, flightlines, and every intensity, color, and near-infrared band metric.
2. Lazuli block runs process one block at a time. Each block of a 900 x 900 ft test took about 8 seconds, for very few points. Find out where that time goes before planning a national run.
3. `lazuli/src/run/BlockRunner.cpp` has its own reader and writer for the run-folder files, besides the ones in `RunFolder.cpp` and in Lazuli's pipeline tab. U14 keeps one.
4. The 36-file region behind the December timings is not on this computer, so U14 needs a benchmark region.

**Tests:** run every script in `tests/python/`, not only those named in Section 8. `RealPipelineIntegrationTest` is skipped unless `FUSION2_REAL_TOOLS_DIR` and `FUSION2_REAL_LIDAR_DIR` are set.

## 1. Goal

Jacob wants FUSION2 (C++ lidar command-line tools) and Lazuli (a lidar program with a graphical interface) joined into one program that can process the whole country and recover from failures.

The end point is one `fusion2.exe`:

- `fusion2 <tool> <options>` runs any tool, and `fusion2 pipeline <options>` runs a chain of tools over tiles.
- `fusion2` with no arguments opens the interface.

Read these first, in `docs/` of this repository:

1. `unified_plan.md`: the full plan, with work packages U1 to U15. It is the main reference.
2. `national_scale_plan.md`: packages F1, F2, L1, L2 and their tests.
3. `run_folder_format.md`: the progress and resume files both programs use.

## 2. What Jacob has decided

- **No support for old versions, settings, or formats.** Jacob is the only user. Change options and formats directly.
- **One implementation of each feature.** Where both programs do the same job (file reader, output writing, planning, progress, and so on), test both, keep the better one, and remove the other. Move useful parts over first.
- **The interface is inspired by Lazuli's simplicity and functions,** but need not keep its code. Do not waste Lazuli code that helps.
- **New colors and labels,** so that less of Lazuli's identity remains. The specific colors and terms in the plan are proposals; show sample screens before the full change.
- **All of Lazuli's outputs in FUSION2,** with reprojection in every relevant tool.
- **Every FUSION2 tool and the pipeline usable from the interface.**
- **The work is published on branches of the public FUSION2 repository.** On the terrain work and the sample lidar files, Jacob said there is nothing sensitive and to push to GitHub.
- **Compiler:** Jacob prefers open source without a strong opinion. GCC (MinGW on Windows) was recommended and is in the plan. Microsoft's is the fallback if Lazuli is slower or unreliable with GCC.

## 3. Where things are

Worktrees are in `C:\Users\Jacob\AppData\Local\national_scale\worktrees\`, and builds in `C:\Users\Jacob\AppData\Local\national_scale\build\`.

State at 21:45. The three branches marked "closing" were being saved by their agents, so run `git log` and `git status` in them before relying on this table.

| Worktree | Branch | State |
|---|---|---|
| `FUSION2_unified` | `feature/unified-lazuli` | **Main branch for the joined program.** GitHub has it up to 85c21f1. The terrain merge (5367f4c) and this file are local only |
| `FUSION2_national` | `feature/national-scale` | Pushed; plan and format only |
| `FUSION2_build` | `unified/one-build` (U5) | Done and merged into the unified branch |
| `FUSION2_terrain` | `unified/terrain-products` (U1) | Done, pushed, merged locally |
| `FUSION2_acq` | `unified/acquisition-products` (U2) | Done, committed at 80ca59b, **not pushed, not merged** |
| `FUSION2_runctl` | `national/run-control` (F1) | Done, pushed at ac24c56, not merged |
| `FUSION2_io` | `national/input-output` (F2) | Closing; pushed at 2531750 |
| `Lazuli_national` | `feature/national-scale`, in the private Lazuli repository | Pushed; format only |
| `Lazuli_blocks` | `national/block-runs` (L1), private repository | Closing; pushed at 74a9cf1, with about 20 changed files for the canopy surface and block runs |
| `Lazuli_pipegui` | `national/pipeline-front-end` (L2), private repository | Closing; pushed at ddccadf, with the new pipeline tab and its tests still uncommitted |

## 4. Work that was interrupted

The terrain merge in `FUSION2_unified` is committed. Its only conflict was in `NOTICE.md`, and both parts were kept. Jacob stopped the build and test step that followed.

- **Build:** the log (`build\FUSION2_unified.build.log`) reaches the packaging step, and 16 tools were written. Its exit code was not seen.
- **Tests of the merged code:** the FUSION2 unit tests passed during the build (`docs/generated/unit_test_results.md`). The Lazuli tests and the terrain end-to-end test have not been run on it.
- **Uncommitted:** the build rewrote `docs/generated/changelog.md` and `docs/generated/unit_test_results.md`. Both changes look right and can be committed.

Jacob approved pushing the terrain work both as its own branch (done) and merged into `feature/unified-lazuli` (not done). Test the merge first, then push.

## 5. Results so far

**Checked directly by the coordinating session**

- U5: one command builds both programs. All 41 Lazuli tests and the FUSION2 unit tests passed on that branch.
- U1: unit and end-to-end tests passed on its own branch. Terrain and canopy results match Lazuli to within rounding, except rumple.

**Reported by the agents, not yet checked independently**

- **F1:** `pipeline` resumes after a forced stop with results equal to an uninterrupted run, refuses changed settings, redoes only the tiles a new file touches, and records empty tiles as `no_data`.
- **F2:** damaged files are named and return exit code 2. Coordinate systems stored at the end of LAS 1.4 files are now read (commit 2531750).
- **U2:** new tools `qareport`, `flightlines`, and `intensityimage`, and a GeoPackage writer. Small differences from Lazuli come from points exactly on cell edges.
- **L1:** the rumple formula is corrected (commit 74a9cf1).

## 6. Known problems

1. **Lazuli's `RumpleCSM` is wrong in the releases.** A level canopy gives 1.41 with 1 m cells instead of 1. Existing layers, and models fitted with them, are affected. The corrected code is only on `national/block-runs`; the copy in `lazuli/` in this repository still has the error.
2. **Tile grids do not line up.** `canopymodel`, `groundfilter`, `densitymetrics`, and `returndensity` start each tile's grid at its lowest point instead of the tile edge. Neighboring tiles were offset by 0.01 to 0.05 ft, and the offset could approach a full cell. **Fix this before any national mosaic.** The tools need a grid-origin option.
3. **Large rasters:** `GDALRaster::Create` was reported to set no BIGTIFF option. Check whether F2 has changed this.
4. **Folders with mixed point formats:** `gridmetrics` takes the format from the first file, so color or near-infrared found only in later files is missed, and files without color add zeros.
5. **An existing test fails:** `test_gridmetrics_raster_input.py` stops at the maximum-height check. The unmodified code fails the same way, so find out whether the test or the tool is wrong.
6. **An error while splitting files** in `TilePointSource.cpp` still ends the whole pipeline run.
7. **Headers are read one at a time and several times,** which will be slow for 100,000 files.
8. **Flightline center lines** can be far too long when samples are sparse, in both programs.
9. **The pipeline does not know the new tools** (`canopystats`, `qareport`, `flightlines`, `intensityimage`) or the new `topometrics` options.

## 7. Next steps, in order

1. Confirm that the three closing agents have stopped and that their work is committed.
2. Test the terrain merge (Section 8), then push `feature/unified-lazuli`.
3. Merge F1 and F2 into `feature/national-scale`, test, and merge that into `feature/unified-lazuli`.
4. Merge U2. Each worktree that builds it needs GDAL with GeoPackage: run `build_gdal_minimal.ps1`, or copy `FUSION2_acq\deps\gdal_minimal`.
5. Merge L1 and L2 into Lazuli's `feature/national-scale`, test, then bring that into `lazuli/` here. That folder was added with `git subtree` from commit e19893e, in squashed form.
6. Connect the real `pipeline.exe` to the Lazuli tab, and test start, stop, and resume.
7. Fix the tile grid problem (Section 6, item 2).
8. Continue with the plan: U14 (choose one of each feature), U3 and U4, U11 (one command-line program), U7, then U15, U8 to U10, U6, U13, and U12. U15 comes before U8, and U13 before U12.

**Merge notes**

- Expect small conflicts where branches add lines to the same lists: `CMakeLists.txt`, `tests/cpp/test_main.cpp`, `CHANGELOG.md`, `README.md`, `docs/_quarto.yml`, and the tool counts in the docs.
- Keep the last block of the root `CMakeLists.txt` last. It lists the tools for `build.ps1`, so the agents' notes about editing `$tool_names` no longer apply on the unified branch.
- **F1 with F2:** after F2's reader counts points, call `inputFileLog.RecordPointsRead(file, pointsRead, message)` in `pipeline.cpp`. Counts must also come from `RunSplitJob`. `pipeline` treats any nonzero exit code from a tool as a failure, including the new code 2.
- **Format file:** add F1's rule that readers ignore rows with fewer fields than the header, and its extra `run_info.json` fields `message` and `stage_settings`. Keep the copies in both repositories the same.
- Lazuli's local branch `perf/sparse-metric-files` belongs to another session and has uncommitted edits. Leave it alone. It changes the same raster-writing code as L1.
- When an option or tool changes, update the FUSION2-examples repository too.

## 8. Build and test

Run from the `FUSION2_unified` folder:

```
powershell -ExecutionPolicy Bypass -File build.ps1 -SkipBoxCopy -Jobs 24 -LocalRoot C:/Users/Jacob/AppData/Local/national_scale/build/FUSION2_unified
powershell -ExecutionPolicy Bypass -File tests/run_all_tests.ps1 -Jobs 24 -LocalRoot C:/Users/Jacob/AppData/Local/national_scale/build/FUSION2_unified
python tests/python/test_terrain_products.py <folder with the exes> <new work folder> --lazuli C:/Users/Jacob/Box/sync/coding/lazuli_releases/Lazuli_v1.0.20261231_191236/Lazuli.exe
```

Add `-SkipLazuli` to either script to leave Lazuli out. After merging F1 and U2, also run:

```
python tests/python/test_pipeline_resume.py <folder with the exes> <new work folder>
python tests/python/test_acquisition_products.py <folder with the exes> <new work folder>
```

Quarto is not on the PATH here, so the manual has not been rendered with any of these changes.

`build.ps1 -Publish` creates a public release. It has not been run for this work.

## 9. Working rules

Jacob's guidance in `C:\Code\AgentGuidance` applies. The rules that matter most here:

- Commits show only Jacob as author, with no co-author or "Generated with" line. Stage files by name.
- Jacob's rules forbid force-push, `reset --hard`, `clean`, `restore`, `checkout -- <path>`, and `branch -D`. Files are not deleted unless Jacob asks.
- Push each finished unit of work.
- Write plain language with American spelling. Update the `.md` and render it with `C:\Code\AgentGuidance\V1\Scripts\render_md.cmd <file> docx`. Use `git add -f` for the `.docx`.
- Keep the Lapis and Lazuli copyright and license notices. Their license requires it.
- Never overwrite a release folder.
