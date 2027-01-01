# Run folder format shared by FUSION2 and Lazuli

Version 1. FUSION2 `pipeline` and Lazuli block runs both write these files. Any program can read them to show progress or decide what to resume, including while the run is active and after a crash. Neither program needs to call the other's code.

The files sit in the processing folder: `<output>/_processing/` by default.

## General rules

- Text is UTF-8. CSV fields that hold a comma, quote, or line break are quoted, with inner quotes doubled.
- CSV columns are found by header name, not position. Readers ignore columns they do not know, and ignore rows with fewer fields than the header (for example a row cut off by a crash).
- Files written whole (`run_info.json`, `tiles.csv`) are written under a temporary name and renamed.
- Files that grow (`pipeline_state.csv`, `input_files.csv`) are only appended to, one complete line per write. A reader ignores a last line with no line break, because a crash can cut it short. A writer that resumes starts on a new line.
- Times are local, `YYYY-MM-DDTHH:MM:SS`.
- Coordinates are in the run's output coordinate system.

## run_info.json

| Field | Meaning |
|---|---|
| `format_version` | 1 |
| `engine`, `engine_version` | `FUSION2` or `Lazuli`, and its version |
| `state` | `planned`, `running`, `finished`, `finished_with_failures`, `stopped` |
| `process_id`, `computer` | the process doing the run. `running` with no such process means the run crashed |
| `started_at`, `updated_at` | start of the latest run, and last change to this file |
| `command` | list of command-line arguments |
| `stages` | ordered list of stage names |
| `settings` | object of option names and values that affect the output |
| `grid` | object: `min_x`, `min_y`, `max_x`, `max_y`, `tile_size_x`, `tile_size_y`, `buffer`, `fixed_tiles` |
| `crs_wkt` | output coordinate system, or an empty string |
| `message` | short plain-language summary of the run's outcome or why it stopped |
| `stage_settings` | object mapping each `settings_key` used in `pipeline_state.csv` to its stage name and settings map, so a later run can name which settings changed |

## tiles.csv

One row per planned tile, written before processing starts: `tile,min_x,min_y,max_x,max_y`. Extents leave out the buffer. In Lazuli a "tile" here is a block.

## pipeline_state.csv

`tile,stage,status,output_path,exit_code,started_at,finished_at,settings_key,input_key,message`

- One row is appended at each change. The last row for a tile and stage is the current one.
- `status` is `running`, `done`, `no_data`, or `failed`.
- `no_data` means no input covers the tile, or it holds no usable points. It is not a failure and is not retried unless `input_key` changes.
- `settings_key` identifies the options that affect this stage's output, including those of earlier stages it reads.
- `input_key` identifies the input files that overlap the tile, by path, size, and modified time.
- A tile and stage is skipped on resume only when its status is `done` or `no_data`, both keys match, and (for `done`) its output file exists.
- `running` in a run whose process is gone counts as unfinished.

Tile status for a map: `failed` if any stage failed; otherwise `running` if any stage is running; `no_data` if the first stage is `no_data`; `done` if every stage in `stages` is done; otherwise `pending`.

## input_files.csv

`path,status,points_expected,points_read,min_x,min_y,max_x,max_y,message`

`status` is `ok`, `damaged` (opened, but fewer points could be read than the header states), or `unreadable`. The last row for a path is the current one.

## stop.request

If this file appears in the processing folder, the program starts no new tiles, lets running ones finish, sets `state` to `stopped`, and exits with code 3. The program removes the file when it starts and when it stops.

## Exit codes

| Code | Meaning |
|---|---|
| 0 | every tile is `done` or `no_data`, and no input file was damaged or unreadable |
| 1 | the run could not start, or stopped on an error that affects the whole run |
| 2 | the run completed, but a tile failed or an input file was damaged or unreadable |
| 3 | stopped by `stop.request` |
