# Compares every band of two multiband metric rasters cell by cell.
# Usage: Rscript compare_metric_rasters.R <raster_a.tif> <raster_b.tif>
# Stops with an error if the rasters differ in size or in any cell value.

# 1. read the two file paths from the command line
    args_cmd = commandArgs(trailingOnly = TRUE)
    if(length(args_cmd) != 2){
        stop("Give exactly two raster paths.")
    }
    path_raster_a = args_cmd[1]
    path_raster_b = args_cmd[2]

# 2. open both rasters
    rast_a = terra::rast(path_raster_a)
    rast_b = terra::rast(path_raster_b)

# Validation 2 (STOP). confirm both rasters have the same size and band count
    if(!identical(dim(rast_a), dim(rast_b))){
        stop("The rasters differ in size or number of bands.")
    }

# 3. compare every band, treating NoData as equal to NoData
#    - all bands are read together, a block of rows at a time: the files store the bands of a cell
#      side by side, so reading one band alone would unpack the whole file again for each band
    n_band = terra::nlyr(rast_a)
    n_row = terra::nrow(rast_a)
    n_cell_different = numeric(n_band)
    max_abs_difference = numeric(n_band)
    rows_per_block = 512
    terra::readStart(rast_a)
    terra::readStart(rast_b)
    for(first_row in seq(1, n_row, by = rows_per_block)){
        n_row_block = min(rows_per_block, n_row - first_row + 1)
        values_a = terra::readValues(rast_a, row = first_row, nrows = n_row_block, mat = TRUE)
        values_b = terra::readValues(rast_b, row = first_row, nrows = n_row_block, mat = TRUE)
        is_one_missing = xor(is.na(values_a), is.na(values_b))
        difference = abs(values_a - values_b)
        difference[is.na(difference)] = 0
        n_cell_different = n_cell_different + colSums(is_one_missing | difference > 0)
        max_abs_difference = pmax(max_abs_difference, apply(difference, 2, max))
    }
    terra::readStop(rast_a)
    terra::readStop(rast_b)

# 4. report the result per raster
    cat("bands:", n_band, "\n")
    cat("cells:", terra::ncell(rast_a), "\n")
    cat("bands with any differing cell:", sum(n_cell_different > 0), "\n")
    if(any(n_cell_different > 0)){
        cat("differing bands:", paste0(names(rast_a)[n_cell_different > 0], " (", n_cell_different[n_cell_different > 0], ")"), "\n")
    }
    cat("total differing cells:", sum(n_cell_different), "\n")
    cat("largest absolute difference:", max(max_abs_difference[is.finite(max_abs_difference)], 0), "\n")

# Validation 4 (STOP). confirm no cell differs
    if(sum(n_cell_different) > 0){
        stop("The rasters differ.")
    }
    cat("IDENTICAL\n")
