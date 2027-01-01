# Roadmap

Work that is planned and not in the current release. Each item was checked against the source and is not implemented.

## Speed and memory

- **More than one thread per LAS file**, and skipping the point pass when no product needs points. Today one thread reads each file and the point pass always runs (see `docs/performance_notes.md`).
- **Tile and block processing** like FUSION2's batch mode, which bounds memory by one tile and allows restarts. A larger redesign.

## Reliability

- **Resume after a failure.** A failed run starts over today; there is no record of finished tiles or files.
- **Per-file vertical units**, so a folder that mixes feet and meters can run in one pass (see `docs/input_data_guidance.md`).

## Products

- **Absolute-elevation point metrics**, alongside the height-above-ground metrics.
- **Individual tree outputs.** Tree tops and crowns are written as per-tile shapefiles today. Planned: one GeoPackage, per-tree height, intensity, and spectral metrics, summary rasters of tree counts, and a wider choice of detection and segmentation algorithms (see `docs/itd_literature_review.md`).
- **Ground model from ground-classified returns** when no ground model is supplied.
- **Remote input**, reading LAS or LAZ from cloud storage.

## Housekeeping

- Port selected upstream Lapis changes made after the fork: skipping invalid DEM files, a per-drive limit on simultaneous reads and writes, and clearer class-filter parsing.
