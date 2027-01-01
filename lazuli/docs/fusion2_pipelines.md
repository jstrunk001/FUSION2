# Running FUSION2 pipelines from Lazuli

The **FUSION2 Pipeline** tab sets up, starts, watches, stops, and resumes runs of FUSION2's `pipeline.exe`. It is separate from Lazuli's own runs: either can be going while the other is used.

![The FUSION2 Pipeline tab during a run](images/fusion2_pipeline_tab.png)

## Starting a run

1. **FUSION2 tools folder.** Choose the folder that holds `pipeline.exe`. When Lazuli is in the same folder as the FUSION2 tools, it finds them by itself and the field is not shown.
2. **Data.** Choose the input folder, the output folder, and, when no stage makes one, a ground model.
3. **Stages.** Add the stages and put them in order with the arrows. Only the options that the chosen stages use are shown. An empty option uses the value shown in gray. Point at **(?)** for an explanation.
4. **Tiles and computer.** Set the tile size, the buffer, and how many tiles to process at once.
5. **Preview tiles** shows the tiles without processing anything. **Start** begins the run.

Problems with the settings are listed above the map, and a button that cannot be used says why when the pointer is over it. The **Command** tab has the same command line, ready to copy into a script.

## Watching a run

The map shows each tile's status. Drag to move it, turn the mouse wheel to zoom, and press **Fit map** to see everything. Point at a tile for its stage, its message, and the location of its log. When there are too many tiles to draw one by one, each small square stands for several tiles. It is red when any of them failed, and yellow when any is running.

Below the map are the failed tiles, the damaged input files, and the output of the program. Selecting a failed tile centers the map on it.

## Stopping and continuing

| Button | What it does |
|---|---|
| Stop | Finishes the tiles in progress, then stops |
| Resume | Processes the tiles that are not finished. Also used after a crash or a power failure |
| Retry failed | Processes only the tiles that failed |
| Force stop | Ends the run at once. Tiles in progress are lost. Only for runs started from this window |
| Rebuild | Starts over and redoes every tile, after asking |

A run continues when Lazuli is closed. To see it again, open Lazuli and choose the same output folder, or use **Open existing run**. This also works for a run started from a script: its settings are filled in from the run folder, and it can be resumed from there.

A run on another computer can be watched and stopped through a shared drive. Lazuli cannot check whether a program on another computer is still going, so it asks before resuming such a run.

Runs by Lazuli itself that use the same progress files can be watched but not controlled. A folder whose files cannot be read is left as it is, with a message that says why.

## Files

Progress is kept in `_processing` inside the output folder, in the files described in [run_folder_format.md](run_folder_format.md). Output of the program goes to `pipeline_output.txt` in the same folder. The tab's settings are saved in `lazulipipeline.ini` next to Lazuli when a run starts. **Save settings** and **Load settings** keep other sets of settings in files of your choice.
