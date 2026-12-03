"""Time how long GDAL takes to decompress whole GeoTIFFs into memory.

Usage (with a GDAL Python install, for example QGIS's python.exe):
    python time_geotiff_decode.py <output.csv> <n_repeats> <tif> [<tif> ...]

For every file, the whole first band is read into memory once to put the
file in the Windows file cache, then read <n_repeats> more times with GDAL
using one thread, and <n_repeats> times with GDAL_NUM_THREADS=ALL_CPUS
(GDAL then decompresses several blocks at the same time). Each timed read
is one row of the output CSV: file, file size, pixel count, data type,
compression, predictor, thread setting, repeat, and seconds.

Used by tests/R/geotiff_compression_decode.qmd.
"""

import csv
import os
import sys
import time

from osgeo import gdal


# 1. helper: read the whole first band of one file and return the seconds taken
def read_whole_band_seconds(path_tif, thread_setting):

    # A. set GDAL's decompression threads for this read
    gdal.SetConfigOption("GDAL_NUM_THREADS", thread_setting)

    # B. open the file and read the whole band, timing only the read
    dataset = gdal.Open(path_tif)
    band = dataset.GetRasterBand(1)
    time_start = time.perf_counter()
    band_values = band.ReadAsArray()
    seconds_read = time.perf_counter() - time_start

    # C. close the file before the next read
    band_values = None
    band = None
    dataset = None
    return seconds_read


# 2. helper: describe one file (size, pixels, data type, compression, predictor)
def describe_tif(path_tif):
    dataset = gdal.Open(path_tif)
    band = dataset.GetRasterBand(1)
    image_metadata = dataset.GetMetadata("IMAGE_STRUCTURE")
    description = {
        "file": os.path.basename(path_tif)
        , "size_mb": os.path.getsize(path_tif) / 1e6
        , "n_pixels": dataset.RasterXSize * dataset.RasterYSize
        , "data_type": gdal.GetDataTypeName(band.DataType)
        , "compression": image_metadata.get("COMPRESSION", "NONE")
        , "predictor": image_metadata.get("PREDICTOR", "1")
    }
    dataset = None
    return description


# 3. main: time every file with one thread and with all threads
def main():

    # A. read the arguments
    path_csv_out = sys.argv[1]
    n_repeats = int(sys.argv[2])
    paths_tif = sys.argv[3:]
    gdal.UseExceptions()
    gdal.SetCacheMax(64 * 1024 * 1024)

    # B. time each file
    list_rows = []
    for path_tif in paths_tif:
        description = describe_tif(path_tif)

        # put the file in the Windows file cache before timing
        read_whole_band_seconds(path_tif, "1")

        for thread_setting in ["1", "ALL_CPUS"]:
            for repeat_i in range(1, n_repeats + 1):
                seconds_read = read_whole_band_seconds(path_tif, thread_setting)
                row = dict(description)
                row["gdal_num_threads"] = thread_setting
                row["repeat_i"] = repeat_i
                row["read_seconds"] = seconds_read
                list_rows.append(row)
                print(row["file"], thread_setting, repeat_i, round(seconds_read, 3), flush=True)

    # C. write the CSV
    with open(path_csv_out, "w", newline="") as file_out:
        writer = csv.DictWriter(file_out, fieldnames=list(list_rows[0].keys()))
        writer.writeheader()
        writer.writerows(list_rows)


if __name__ == "__main__":
    main()
