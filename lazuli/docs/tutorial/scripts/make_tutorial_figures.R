# Builds the picture files used by docs/tutorial/index.html from one finished Lazuli run.
#
# Usage:
#   Rscript docs/tutorial/scripts/make_tutorial_figures.R <run_folder> <image_folder> <console_text_file>
#
# <run_folder> is the output folder of a Lazuli run made with --qa-report and
# --flightline-vector. <console_text_file> is the text the program printed during
# that run. Pictures are PNG (not TIFF) because they are shown on a web page.

# 1. read the command line arguments

    args_in = commandArgs(trailingOnly = TRUE)
    if(length(args_in) != 3){
        stop("Give three arguments: run folder, image folder, console text file.")
    }
    dir_run = args_in[1]
    dir_img = args_in[2]
    path_console = args_in[3]
    dir.create(dir_img, showWarnings = FALSE, recursive = TRUE)

# 2. define helper functions

    # A. save a ggplot as a PNG of a fixed size
    fn_save_png = function(plot_in, name_file, width_in = 6, height_in = 5){
        path_png = file.path(dir_img, name_file)
        ragg::agg_png(path_png, width = width_in, height = height_in, units = "in", res = 130)
        print(plot_in)
        grDevices::dev.off()
        cat("wrote", path_png, "\n")
    }

    # B. turn a one-band raster into a data.frame of cell centers and values
    fn_raster_to_df = function(rast_in, name_value){
        df_cells = as.data.frame(rast_in, xy = TRUE, na.rm = TRUE)
        names(df_cells) = c("x", "y", name_value)
        return(df_cells)
    }

    # C. map one raster with a continuous color scale
    fn_map_raster = function(rast_in, name_value, title_in, palette_in = "viridis"){
        df_cells = fn_raster_to_df(rast_in, name_value)
        p_map = ggplot2::ggplot(df_cells, ggplot2::aes(x = x, y = y, fill = .data[[name_value]])) +
            ggplot2::geom_raster() +
            ggplot2::scale_fill_viridis_c(option = palette_in, name = name_value) +
            ggplot2::coord_equal() +
            ggplot2::labs(title = title_in, x = "Easting (m)", y = "Northing (m)") +
            ggplot2::scale_x_continuous(n.breaks = 4) +
        ggplot2::theme_minimal(base_size = 11)
        return(p_map)
    }

# 3. map the products of the run

    # A. canopy surface model, 1 m cells
    rast_csm = terra::rast(file.path(dir_run, "CanopySurfaceModel", "CanopySurfaceModel_Col1_Row1_Meters.tif"))
    p_csm = fn_map_raster(rast_csm, "height_m", "Canopy surface model (1 m cells)")

    # B. tree tops over the canopy surface model
    sf_tree_tops_file = sf::st_read(file.path(dir_run, "TreeApproximateObjects", "Points", "TAOs_Col1_Row1.shp"), quiet = TRUE)
    sf_tree_tops = sf::st_transform(sf_tree_tops_file, terra::crs(rast_csm))
    df_tree_tops = as.data.frame(sf::st_coordinates(sf_tree_tops))
    names(df_tree_tops) = c("x", "y")
    df_csm_cells = fn_raster_to_df(rast_csm, "height_m")
    p_tops = ggplot2::ggplot() +
        ggplot2::geom_raster(data = df_csm_cells, ggplot2::aes(x = x, y = y, fill = height_m)) +
        ggplot2::geom_point(data = df_tree_tops, ggplot2::aes(x = x, y = y), color = "red", size = 1.2) +
        ggplot2::coord_equal() +
        ggplot2::scale_fill_viridis_c(option = "viridis", name = "height_m") +
        ggplot2::labs(title = "Tree tops (red) over the canopy model", x = "Easting (m)", y = "Northing (m)") +
        ggplot2::scale_x_continuous(n.breaks = 4) +
        ggplot2::theme_minimal(base_size = 11)

    # C. 95th percentile height, all returns, 30 m cells
    rast_ht = terra::rast(file.path(dir_run, "PointMetrics", "AllReturns", "ht_metrics.tif"))
    rast_ht_p95 = rast_ht[["ht_p95"]]
    p_ht_p95 = fn_map_raster(rast_ht_p95, "ht_p95", "ht_p95: 95th percentile height (30 m cells)")

    # D. canopy cover, all returns, 30 m cells
    rast_cover = terra::rast(file.path(dir_run, "PointMetrics", "AllReturns", "cover_metrics.tif"))
    rast_canopy_cover = rast_cover[["canopy_cover"]]
    p_cover = fn_map_raster(rast_canopy_cover, "canopy_cover", "canopy_cover (30 m cells)", "magma")

    # E. pulse density from the acquisition quality report, 10 m cells
    rast_pulse = terra::rast(file.path(dir_run, "QualityAssurance", "PulseDensity_10m.tif"))
    p_pulse = fn_map_raster(rast_pulse, "pulses_per_m2", "Pulse density (10 m cells)", "plasma")

    # F. mean ground elevation from the ground model
    rast_elevation = terra::rast(file.path(dir_run, "Topography", "MeanElevation_Meters.tif"))
    p_elevation = fn_map_raster(rast_elevation, "elevation_m", "Mean elevation (30 m cells)", "cividis")

    # G. save the six maps
    fn_save_png(p_csm, "product_csm.png")
    fn_save_png(p_tops, "product_tree_tops.png")
    fn_save_png(p_ht_p95, "product_ht_p95.png")
    fn_save_png(p_cover, "product_canopy_cover.png")
    fn_save_png(p_pulse, "product_pulse_density.png")
    fn_save_png(p_elevation, "product_elevation.png")

# Validation 3 (STOP). confirm all six map files were written
    nms_expected = c("product_csm.png", "product_tree_tops.png", "product_ht_p95.png", "product_canopy_cover.png", "product_pulse_density.png", "product_elevation.png")
    is_written = file.exists(file.path(dir_img, nms_expected))
    if(!all(is_written)){
        stop("Missing map files: ", paste(nms_expected[!is_written], collapse = ", "))
    }

# 4. render selected pages of the final metadata PDF

    # A. find the PDF
    path_pdf = list.files(dir_run, pattern = "_Lazuli_Metadata_FINAL\\.pdf$", full.names = TRUE)
    if(length(path_pdf) != 1){
        stop("Expected exactly one *_Lazuli_Metadata_FINAL.pdf in the run folder.")
    }

    # B. find each page by a phrase printed on it
    txt_pages = pdftools::pdf_text(path_pdf)
    phrases_pages = c(
        pdf_cover = "Processed Using"
        , pdf_run_parameters = "RunParameters Folder"
        , pdf_point_filters = "Outlier Filter"
        , pdf_point_metrics = "PointMetrics folder"
        , pdf_quality_assurance = "Acquisition Quality Assurance"
        , pdf_final_status = "Final Processing Status"
        , pdf_project_map = "Project Map"
    )

    # C. render each page at 90 dpi
    for(page_i in 1:length(phrases_pages)){
        name_page = names(phrases_pages)[page_i]
        idx_page = grep(phrases_pages[page_i], txt_pages, fixed = TRUE)
        if(length(idx_page) == 0){
            warning("No page contains: ", phrases_pages[page_i])
            next
        }
        path_png = file.path(dir_img, paste0(name_page, ".png"))
        suppressWarnings(pdftools::pdf_convert(path_pdf, format = "png", pages = idx_page[length(idx_page)], dpi = 90, filenames = path_png, verbose = FALSE))
    }

    # D. circle the project area on the project map page
    # (the project is a few pixels wide on a page-sized map, so it is easy to miss)
    path_map_png = file.path(dir_img, "pdf_project_map.png")
    if(file.exists(path_map_png)){

        # find the colored (orange or blue) outline pixels inside the map frame
        array_map = png::readPNG(path_map_png)
        n_row_map = dim(array_map)[1]
        n_col_map = dim(array_map)[2]
        row_top = round(0.20 * n_row_map)
        row_bottom = round(0.78 * n_row_map)
        array_frame = array_map[row_top:row_bottom, , , drop = FALSE]
        is_colored = (abs(array_frame[, , 1] - array_frame[, , 3]) > 0.35)
        idx_colored = which(is_colored, arr.ind = TRUE)

        # draw a red circle around the center of the colored pixels
        if(nrow(idx_colored) > 0){
            row_center = mean(idx_colored[, 1]) + row_top - 1
            col_center = mean(idx_colored[, 2])
            im_map = magick::image_read(path_map_png)
            im_map_draw = magick::image_draw(im_map)
            symbols(col_center, row_center, circles = 20, inches = FALSE, add = TRUE, fg = "red", lwd = 4)
            grDevices::dev.off()
            magick::image_write(im_map_draw, path_map_png, format = "png")
        }else{
            warning("No project outline found on the project map page.")
        }
    }

# 5. render the console text of the run as a terminal-style picture

    lines_console = readLines(path_console, warn = FALSE)

    # A. keep only the first run's lines (the program prints its messages twice)
    idx_done = which(lines_console == "Done!")
    if(length(idx_done) > 0){
        lines_console = lines_console[1:idx_done[1]]
    }

    # B. shorten long folder paths so lines fit
    pattern_folder = paste0("[A-Za-z]:[^ ]*", basename(dir_run), "[/\\\\]")
    lines_console = gsub(pattern_folder, "<output folder>/", lines_console)
    lines_console = gsub("(.{110}).*", "\\1...", lines_console)

    # C. draw the lines as white text on a dark background
    df_console = data.frame(y = length(lines_console):1, text = lines_console)
    p_console = ggplot2::ggplot(df_console, ggplot2::aes(x = 0, y = y, label = text)) +
        ggplot2::geom_text(hjust = 0, family = "mono", size = 2.9, color = "#d4d4d4") +
        ggplot2::scale_x_continuous(limits = c(0, 100), expand = c(0, 0)) +
        ggplot2::scale_y_continuous(expand = ggplot2::expansion(add = 1)) +
        ggplot2::theme_void() +
        ggplot2::theme(plot.background = ggplot2::element_rect(fill = "#1e1e1e", color = NA))
    fn_save_png(p_console, "cli_console_output.png", width_in = 10, height_in = 0.17 * length(lines_console) + 0.4)

# Validation 5 (INSPECT). look at the console picture and the rendered PDF pages
    print(list.files(dir_img, pattern = "\\.png$"))
