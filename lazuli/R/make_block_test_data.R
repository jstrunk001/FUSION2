# Makes a small set of neighboring lidar files and two elevation rasters for
# test_block_runs.R, from one full-size lidar tile in US survey feet.
#
#   Rscript R/make_block_test_data.R <full_tile.laz> <output_folder>
#
# Folders written:
#   las_feet/    nine neighboring files, heights in feet
#   las_mixed/   the same nine files; four of them with heights in meters
#   dem/         two overlapping ground rasters in feet

# 1. read the arguments
    args_in = commandArgs(trailingOnly = TRUE)
    if(length(args_in) != 2){
        stop("Usage: Rscript make_block_test_data.R <full_tile.laz> <output_folder>")
    }
    path_tile = args_in[1]
    dir_out = args_in[2]
    dir_feet = file.path(dir_out, "las_feet")
    dir_mixed = file.path(dir_out, "las_mixed")
    dir_dem = file.path(dir_out, "dem")
    for(dir_i in 1:3){
        dir.create(c(dir_feet, dir_mixed, dir_dem)[dir_i], recursive = TRUE, showWarnings = FALSE)
    }

# 2. read a 900 ft square of points and keep every second point
    x_start = 1024200
    y_start = 599000
    file_width = 300
    las_square = lidR::readLAS(
        path_tile
        , filter = sprintf("-keep_xy %d %d %d %d -keep_every_nth 2", x_start, y_start, x_start + 900, y_start + 900)
    )

    # Validation 1 (STOP). the square holds points
    if(nrow(las_square@data) < 100000){
        stop("Too few points in the test square")
    }

# 3. build the ground rasters, 60 ft wider than the points, with an overlap
    square_extent = terra::ext(x_start - 60, x_start + 960, y_start - 60, y_start + 960)
    ground_grid = terra::rast(square_extent, resolution = 3, crs = "EPSG:2927")
    ground_points = las_square@data[Classification == 2L]
    ground_vector = terra::vect(as.matrix(ground_points[, c("X", "Y")]), atts = data.frame(Z = ground_points$Z), crs = "EPSG:2927")
    ground_raw = terra::rasterize(ground_vector, ground_grid, field = "Z", fun = "mean")
    for(fill_i in 1:60){
        ground_raw = terra::focal(ground_raw, w = 3, fun = "mean", na.policy = "only", na.rm = TRUE)
    }
    ground_west = terra::crop(ground_raw, terra::ext(x_start - 60, x_start + 480, y_start - 60, y_start + 960))
    ground_east = terra::crop(ground_raw, terra::ext(x_start + 420, x_start + 960, y_start - 60, y_start + 960))
    terra::writeRaster(ground_west, file.path(dir_dem, "ground_west.tif"), overwrite = TRUE)
    terra::writeRaster(ground_east, file.path(dir_dem, "ground_east.tif"), overwrite = TRUE)

# 4. write the nine files, in feet and with four of them in meters
    crs_feet = sf::st_crs("EPSG:2927+6360")
    crs_meter_heights = sf::st_crs("EPSG:2927+5703")
    meters_per_foot = 1200 / 3937
    for(file_i in 1:9){
        col_i = (file_i - 1) %% 3
        row_i = (file_i - 1) %/% 3
        x_low = x_start + col_i * file_width
        y_low = y_start + row_i * file_width
        las_file = lidR::filter_poi(las_square, X >= x_low & X < x_low + file_width & Y >= y_low & Y < y_low + file_width)
        name_file = sprintf("part_%d_%d.laz", row_i, col_i)
        las_file = lidR::las_update(las_file)
        sf::st_crs(las_file) = crs_feet
        lidR::writeLAS(las_file, file.path(dir_feet, name_file))

        if(file_i %% 2 == 0){
            z_scale_new = 0.0001
            z_meters = round(las_file@data$Z * meters_per_foot / z_scale_new) * z_scale_new
            las_file@data$Z = z_meters
            las_file@header@PHB[["Z scale factor"]] = z_scale_new
            las_file@header@PHB[["Z offset"]] = 0
            las_file = lidR::las_update(las_file)
            sf::st_crs(las_file) = crs_meter_heights
        }
        lidR::writeLAS(las_file, file.path(dir_mixed, name_file))
    }
    cat("Test data written to", dir_out, "\n")
