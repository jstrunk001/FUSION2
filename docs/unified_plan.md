# Plan: one program suite with the Lazuli interface and all Lazuli outputs in FUSION2

2026-12-31. Extends `national_scale_plan.md`. Branch: `feature/unified-lazuli`.

## 1. Goal

- **The end point is one program, `fusion2.exe`,** holding every tool, the pipeline, and the Lazuli interface (Section 7). Started without arguments, it opens the interface.
- Lazuli's source sits in `lazuli/` in this repository. Until the programs are joined, `Lazuli.exe` is built into the same folder as the FUSION2 tools.
- FUSION2 command-line tools can produce every output Lazuli produces.
- Every tool that reads spatial data can read inputs in different coordinate systems and write in a chosen one.
- **One implementation of each feature.** Where both programs do the same job, the better one is kept and the other is removed (Section 8). Both stay only until that comparison is done.

**Publication.** This work is developed in the public FUSION2 repository on `feature/unified-lazuli` and branches named `unified/...`. Lazuli's own repository stays as it is.

**No support for earlier versions.** Options, settings files, and run folders may change without a conversion step or a second name for the old form. A program that finds a run folder or settings file it cannot read says so, changes nothing in it, and stops. The FUSION2-examples scripts are updated whenever an option changes.

## 2. Outputs to add

| Lazuli output | FUSION2 today | Work |
|---|---|---|
| Curvature, profile and plan curvature, solar radiation index, ruggedness, topographic position, mean elevation | Slope and aspect only | U1: extend `topometrics` |
| Canopy surface summaries: maximum, mean, standard deviation, rumple | None | U1: new tool |
| Pulse density, ground returns, flightline count, summary table | `returndensity`, `catalog` cover part | U2: new tool |
| Flightline center lines and extents | None | U2: new tool |
| Fine-scale mean intensity | None | U2: new tool |
| GeoPackage output | The bundled GDAL has no GeoPackage writer | U2: enable it |
| Near-infrared and other spectral metrics | Partly, through `/rgb` | U2: check and fill gaps |
| Canopy surface gap filling and smoothing choices | Partly | U3 |
| Tree points, crown polygons, crown height raster, both segmentation methods | Table and crown raster, one method | U3 |
| Area-of-interest mask with buffer, holes, invert, clip | Polygons in two tools | U4 |
| First and all returns in one run | Separate runs | U4 |
| Run report (PDF), settings files, diagnostic GeoPackage, tile layout | None | U6 |

## 3. Reprojection

`/outcrs`, `/incrs`, `/dtmcrs`, and `/noautoz` get the same meaning in every tool as in `gridmetrics`.

| Tools | Package |
|---|---|
| `topometrics`, `gridsurfacestats`, new raster tools | U1 |
| New point tools | U2 |
| `canopymaxima`, `treeseg` | U3 |
| `canopymodel`, `groundfilter`, `clipdata`, `filterdata`, `thindata`, `returndensity`, `densitymetrics`, `catalog`, polygon files in `cloudmetrics` and `clipdata` | U4 |
| `pipeline` | F1 (under way) |

Rasters are resampled at most once, before any derived value is computed. Slope, aspect, and curvature are computed after reprojection, never reprojected themselves.

## 4. Order

1. **Now:** U1 terrain and canopy summaries, U2 acquisition products and GeoPackage, U5 one build for both programs.
2. **After the F1, F2, L1, and L2 branches merge:** U3 trees, U4 point-tool reprojection and masks. These edit files F2 is changing.
3. **Choose:** U14 compares the two versions of each shared feature, and the better one is kept (Section 8). U3 and U4 build on the versions chosen, so their parts of the comparison come first.
4. **One command-line program:** U11 joins the tools into `fusion2.exe` (Section 7). It comes before U7 because both change every tool.
5. **Interface:** U7 to U10 expose every tool and `pipeline` through Lazuli (Section 6).
6. **Comparison of products:** U6 adds the run report and settings files, and compares all outputs with Lazuli's.
7. **Long term:** U12 moves the interface into `fusion2.exe`, and `Lazuli.exe` is no longer built.

## 5. Acceptance

- Each ported product matches Lazuli's on the same input and grid. Differences are measured and explained.
- Each tool gives the same result, within a stated tolerance, for a mixed-system folder and for the same data converted beforehand.
- With no coordinate options and one input system, existing outputs do not change.
- All unit tests in both programs pass, and both build from one script.

## 6. Every FUSION2 tool through the Lazuli interface

### Design approach

The interface follows Lazuli's simplicity and functions. It does not have to keep Lazuli's underlying code.

- **Keep what makes Lazuli easy:** a few plain tabs, sensible defaults, short help beside each setting, a map of the data and progress, and one start button. Less common settings stay under Advanced.
- **Keep its functions:** each thing a user can do in Lazuli today is listed before work starts, and each is kept, improved, or dropped with a stated reason.
- **Reuse Lazuli's code by default,** in particular the window, map, file pickers, coordinate system entry, unit handling, progress lists, and settings checks.
- **Replace a part only when** FUSION2 has a simpler or better one, or when the part is tied to an engine feature that was not chosen (Section 8). For example, forms built from tool descriptions replace forms written by hand.
- **Before any Lazuli code is removed,** it is checked for pieces worth moving: algorithms, checks, tests, and fixes for unusual files.

### Name, colors, and labels

The interface is presented as part of FUSION2, with its own look. Lazuli's name, colors, and terms are phased out of what the user sees.

- **Name:** the window title, icon, messages, reports, and output files say FUSION2. "Lazuli" stays only in the history and the license notices.
- **Colors:** a light neutral background with a deep teal accent replaces the dark background with purple tabs. A dark version can be chosen. All colors are set in one file, so they are easy to change.
- **Status colors** can be told apart by color-blind users, and none relies on color alone:

| Status | Color |
|---|---|
| Waiting | Gray outline |
| Running | Amber |
| Done | Blue |
| No data | Light gray with hatching |
| Failed | Red-orange with a cross |

- **Labels** use everyday terms, the same ones in the interface, help, reports, and output names:

| Now | New |
|---|---|
| Las Files | Point data |
| Ground Model | Ground |
| Canopy Surface Model, CSM | Canopy surface |
| Tree ID, TAO | Trees, tree tops, crowns |
| Topography | Terrain |
| Fine-Scale Intensity | Intensity image |
| QA Report | Data quality |
| Messages with codes such as "Cat8H:" | The same message without the code |

- **Required notices stay.** Code from Lapis and Lazuli keeps its copyright and license text in the source files, in `NOTICE.md`, and in an About window. The license requires this, and it does not allow the University of Washington's name to be used to promote the program.

### What the user sees

One **FUSION2 tools** area in Lazuli with three parts:

| Part | Purpose |
|---|---|
| **Single tool** | Pick any tool from a grouped list, fill in a form, run it, see its messages, and open the result on the map |
| **Pipeline** | Build an ordered chain of tools, preview tiles, start, stop, resume, retry failed tiles, and watch the progress map |
| **Runs** | History of single-tool and pipeline runs, with settings, state, and outputs. Any run can be reopened, resumed, or used as the starting point for a new one |

Tools are grouped by what the user wants to do:

| Group | Tools |
|---|---|
| Inspect data | `catalog`, `qareport`*, `flightlines`* |
| Prepare points | `clipdata`, `filterdata`, `thindata` |
| Ground and terrain | `groundfilter`, `topometrics` |
| Canopy surface | `canopymodel`, `canopystats`*, `gridsurfacestats` |
| Metrics | `gridmetrics`, `cloudmetrics`, `densitymetrics`, `returndensity`, `intensityimage`* |
| Trees | `canopymaxima`, `treeseg` |

Tools marked * are being written in U1 and U2.

### How forms stay correct

**Each tool describes its own options, and Lazuli builds the form from that description.** Forms written by hand for 19 tools would fall out of step with the tools. Every tool gets a `/describe` option that prints JSON:

| Field | Meaning |
|---|---|
| `tool`, `version`, `summary`, `group` | What the tool is |
| `inputs`, `outputs` | For each: name, kind (points, raster, vector, table), file or folder, required or not, file extensions |
| `options` | For each: name, label, help text, type, default, units, limits, allowed values, basic or advanced, and section |
| `rules` | Options that need or exclude each other, for example `/noraster` needs `/output-table` |
| `pipeline_stage` | Whether `pipeline` can run it, and what it reads and writes |

Option types are flag, whole number, number, text, choice, list of numbers, extent, file, folder, coordinate system, and field name. Units are horizontal, vertical, degrees, percent, or none, so the form can show feet or meters from the input.

- The description comes from the same `ArgumentParser` registrations that read the command line and print `/?`, so the three cannot disagree. Today's parser stores only a name, help text, and default, so each registration needs its type and limits added.
- `ArgumentParser` currently accepts unknown options silently. Tools will report them, so a misspelled option is an error and not an ignored setting.
- `pipeline` forwards a fixed list of options today. It will take its list from the stage descriptions, so every stage option is available in a chain, and a value can be set for one stage only (`/canopymodel.cellsize:1`).
- Lazuli reads the descriptions at startup from the tools built with it, and shows a tool it has never seen before without a new Lazuli build.

### Running and tracking

- **All runs are separate programs,** started by the process control written for the pipeline tab. A tool crash cannot close Lazuli.
- **Single runs use the same run folder files as `pipeline`,** with one tile, so the Runs list and the map read one format. Tools report progress as lines of the form `PROGRESS <done> <total> <text>`, turned on with `/progress`.
- **Exit codes** 0 to 3 mean the same for every tool (`run_folder_format.md`).
- **The command line is always shown** and can be copied into a script. Settings save to a file that both Lazuli and the command line can load (`/settings:<file>`).
- **Checks before a run:** missing inputs, mixed or missing coordinate systems, mixed vertical units, outputs that would be overwritten, and free disk space.
- **Outputs open on the map.** Rasters are drawn from overviews and vectors by outline, so a large VRT does not have to fit in memory. Tables open in a preview of the first rows.

### How existing Lazuli tabs fit

The current tabs keep working with Lazuli's own engine. Each Lazuli product gains a **Run with FUSION2** choice once its FUSION2 version has been shown to match. Choosing it turns the tab's settings into a pipeline, shown in the Pipeline part where it can be changed. The default switches product by product. After a product has switched, the version not chosen is removed, and so is the choice.

### Work packages

| Package | Work | Depends on |
|---|---|---|
| U7 Tool descriptions | Typed options in `ArgumentParser`, `/describe`, unknown-option errors, `/settings`, `/progress`, all tools | F1, F2, U1 to U4, and U11 merged |
| U8 Form builder and single-tool runs | Read descriptions, draw forms, check input, run, show messages and results | U7 format; L2 process control |
| U15 New look and labels | Colors in one file, name, icon, labels, messages, and report text; sample screens for approval before the full change | L1 and L2 merged; before U8 |
| U9 Full pipeline editor | Every stage and option, one-stage values, saved chains, ready-made chains | U7, L2 |
| U10 Runs list, map layers, product presets | History, output display, **Run with FUSION2** | U8, U9, U6 comparisons |

The `/describe` format is fixed first and written down in `docs/tool_description_format.md`, so U7 and U8 can proceed at the same time.

Ready-made chains to ship with U9:

1. Ground, canopy height, tree tops and crowns
2. Gridded metrics with an existing ground model
3. Terrain products from a ground model
4. Acquisition check: catalog, quality report, flightlines
5. All standard Lazuli products

### Tests

- Every tool: `/describe` is valid JSON, lists exactly the options the parser accepts, and its defaults equal the values used when the option is left out.
- Every tool: a form filled with defaults gives the same output as the same command typed by hand.
- Each rule is enforced by both the form and the tool.
- A made-up tool with one option of every type draws correctly (checked from a screenshot) and runs.
- Paths with spaces and non-English characters work from form to output.
- A run started in Lazuli can be resumed from the command line, and the reverse.
- Lazuli stays responsive with a 100,000-tile run open, and when a tool fails, hangs, or is missing.

### Risks

- **The largest change touches every tool** (U7), so it waits until the other tool branches have merged.
- **Tools such as `cloudmetrics` have many options.** Only the basic ones show at first; the rest sit under Advanced.

## 7. One program: fusion2.exe

### How it is used

| Command | Result |
|---|---|
| `fusion2` (or a double-click) | Opens the interface |
| `fusion2 gui <settings or run folder>` | Opens the interface with that file or run loaded |
| `fusion2 gridmetrics <options>` | Runs one tool; the same form for every tool |
| `fusion2 pipeline <options>` | Runs a chain of tools over tiles |
| `fusion2 lazuli <options>` | Temporary: runs Lazuli's own engine until every feature has been chosen, then is removed |
| `fusion2 help`, `fusion2 <tool> /?` | Lists the tools, or one tool's options |
| `fusion2 describe` | Prints the description of every tool, which the interface uses to build its forms |

An unknown tool name prints the list of tools and returns an error. It never opens the interface, so a mistyped command in a script cannot leave a window waiting.

### Why

Each of the 15 tools holds its own copy of the same libraries: about 27 MB each and 400 MB together, in a 228 MB download. One program holds them once. It also cannot be a mixture of versions, and there is one file to copy to another computer. The expected size is 30 to 35 MB for the tools, and more with the interface; both are estimates until built.

### Design

- **Each job is still a separate process.** The interface starts `fusion2 pipeline`, which starts `fusion2 <tool>` for each tile. A crash in a tool does not close the interface or end the run.
- **Each tool's `main` becomes a function** in a table of tool names. The dispatcher, `help`, `describe`, the pipeline, and the interface all read that table.
- **One compiler family: GCC** (MinGW on Windows). It is open source, already FUSION2's standard on Windows, and the same family that builds the Linux version. Lazuli is moved to it in U13. Microsoft's compiler is the fallback if Lazuli turns out slower or unreliable with GCC.
- **Linux stays supported, without the interface.** The interface is a build option, off on Linux, so cloud machines get the command-line tools alone. The same `fusion2 <tool>` commands work on both systems.
- **Console and window.** `fusion2.exe` is built as a console program so that scripts wait for it and receive its messages and exit code. A double-click must not leave an empty console window open. Recent Windows 11 versions have a setting for this in the program's embedded settings; on earlier versions the console is closed at startup and may flash briefly.
- **The interface loads only when asked for.** Tools do not start graphics code, so they work on servers with no display.
- **The coordinate system database** (`proj.db`) is built into the program if start-up time allows, so that one file is enough. Otherwise it stays beside the program.
- **Long runs use a fixed copy.** Windows locks a running program, so each release keeps its own folder, and the run folder records the version used.

### Work packages

| Package | Work | Depends on |
|---|---|---|
| U11 One command-line program | Tool table and dispatcher, pipeline starts its own file, packaging, FUSION2-examples and manual updated | F1, F2, L1, L2, U1 to U5 merged; before U7 |
| U13 Build Lazuli with GCC | Libraries Lazuli needs, small source changes, replacement for the crash guard on damaged files, comparison with the Microsoft build | L1, L2, and U5 merged |
| U12 Interface inside `fusion2.exe` | Lazuli built as a library, one set of GDAL, PROJ, and LAS libraries, no-argument start, console handling, one release | U7 to U10, and U13 |

### Tests

- Every tool gives identical output from `fusion2 <tool>` and from its separate program, and takes the same time within measurement noise.
- Start-up time is measured, because a national run starts a process for every tile and stage.
- Lazuli built with GCC gives the same outputs as the Microsoft build, and its run time and peak memory are compared on a multi-file project using many threads.
- No arguments opens the interface. A wrong tool name returns an error without opening it.
- Exit codes and messages reach PowerShell, a batch file, and a program reading the output through a pipe.
- Stopping a tool in the middle of a tile leaves the interface and the run intact, and the run resumes.
- The tools run in a Windows session with no display, and on Linux.

### Risks

- **Damaged files in Lazuli.** Lazuli uses a feature of Microsoft's compiler to survive a crash inside the file reader. GCC has no equivalent, so files are checked in a separate process instead.
- **Two sets of libraries.** FUSION2 and Lazuli use different LAS readers, and Lazuli replaces the standard memory allocator. One reader and one allocator are chosen (Section 8) before the programs are joined.
- **Every command changes.** Scripts, FUSION2-examples, the manual, and the national project's commands are updated together in U11.

## 8. One implementation of each feature

### Rule

For every job that both programs do, the two versions are tested on the same data, one is chosen, and the other is removed from the code. The result may combine them, for example Lazuli's reading order with FUSION2's reader. Useful parts of the version not chosen, including its tests and its fixes for unusual data, are moved over before it is removed. No feature ships in two versions, and there is no switch between them. Git history and the separate Lazuli repository keep the removed code.

Versions are judged in this order:

1. **Correct results,** including for damaged files and mixed coordinate systems.
2. **Recovery** after a crash or power loss.
3. **Speed and peak memory** on national-sized blocks.
4. **Simplicity,** and working on both Windows and Linux.

A difference in results is explained before speed is considered.

### Shared features

"Leaning" is a starting expectation from code and earlier measurements. The test decides.

| Feature | FUSION2 | Lazuli | Leaning | Deciding test |
|---|---|---|---|---|
| Point file reader | LASzip; reads LAS, LAZ, and COPC with its spatial index | lazperf, with a 4 MB read buffer | Open | Same files, same attributes: points per second, all LAS formats, damaged and cut-off files, memory |
| Reading order | By tile; `gridmetrics` on a folder now works by file | By file, each read once for all products | Lazuli | 36-file region and a full block: time, memory, number of times each point is read |
| One large file on many threads | Supported in `gridmetrics` | One thread per file | FUSION2 | One file of a billion points |
| Several products in one pass | Each tool reads the points again | One read feeds all products | Lazuli | Metrics, canopy surface, density, and flightlines together against separate tools |
| Memory for canopy heights | Compared during U14 | Exact-size arrays filled in batches | Open | Peak memory on the same block |
| Point metric formulas | Original | Ported from FUSION2 | FUSION2 | Already agree to about 6e-8; keep one copy |
| Planning and tiling | Tiles with buffers, per-tile stages | Whole-area grid and tiles; block runs being added | Combine | Estimated against actual memory; uneven and sparse areas |
| Resume and failure handling | `pipeline_state.csv` per tile and stage | Block runs using the same file format | Shared format; one writer | Stop at random points, resume, compare with an uninterrupted run |
| Progress and messages | Status lines and state file | Map, stage list, warnings list | Lazuli's display fed by the state file | 100,000 tiles; reopening during a run |
| Raster output | One GeoTIFF or tiles under a VRT; optional COG | Tiled GeoTIFF, compressed when the run ends; large-file support | Combine: compressed tiles under a VRT, large-file support | Write time, size, read time in GIS, recovery after a cut-off write |
| Output names, folders, and bands | One folder per tool | One folder per product | Open | One scheme for both, chosen before U11 |
| Coordinate systems and units | `CrsOptions`, per-file conversion | Per-file conversion, checks between neighbors, unit checks | Combine | Mixed systems, feet and meters, missing systems |
| Ground model use | Raster or folder mosaicked on the fly | Several ground models with algorithms to choose from | Open | Height differences at tile edges; time with thousands of tiles |
| Canopy surface and gap filling | `canopymodel` | Surface and fill algorithms | Open | Surface differences by point density |
| Tree tops and crowns | `canopymaxima`, `treeseg` | Two segmentation methods | Open | Same surface: counts, heights, crown areas, tile edges. Distinct methods, such as two segmentation algorithms, both stay as choices |
| Terrain products | `topometrics` | Topography products | FUSION2 after U1 | Agreement and time |
| Canopy surface summaries | `canopystats` (U1) | Canopy surface metrics; rumple is wrong unless cells are about 1.4 units wide | FUSION2 | Agreement after the rumple fix |
| Area-of-interest masks | Polygons in two tools | Buffer, holes, invert, clip | Lazuli | Agreement with GIS clipping |
| Settings files | Command line | `.ini` files | One format for both | Round trip between interface and command line |
| Logs and run report | Console text, metadata files | PDF report, warnings list | Combine | Review |

Different methods that give a user a real choice, such as two segmentation algorithms, are not duplicates. Two copies of the same method are.

### What is already measured

On 36 files (6.2 GB, 20 m cells, the same 187 bands) in December 2026, one run each plus one repeat of FUSION2:

| Program | Time | Peak memory |
|---|---|---|
| FUSION2 0.0.6 `gridmetrics`, by tile | 289 s and 253 s | 4.3 GB |
| Lapis (now Lazuli), by file | 101 s | 9.7 to 10.3 GB |

Nearly all of the gap came from idle threads, as total processor time was similar. On a single file of 17 million points FUSION2 was faster: 14 to 17 s against about 20 s. `gridmetrics` has changed since, so U14 repeats these runs with the current versions.

### Work package

| Package | Work | Depends on |
|---|---|---|
| U14 Choose one of each | Test data sets and repeatable comparison scripts, results table with a recommendation for each feature, then merging the chosen version and removing the other, one feature per commit | F1, F2, L1, L2, U1, U2, and U5 merged |

Order within U14: point reader, reading order and multi-product pass, planning and resume, raster output, coordinate systems, then the remaining products. Timings are repeated at least three times with nothing else running.

The results are written to `docs/feature_choices.md`. Each removal follows its recorded result and passes the full tests of both programs.
