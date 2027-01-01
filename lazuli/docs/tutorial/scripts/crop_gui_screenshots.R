suppressMessages(library(magick))
shots = commandArgs(TRUE)[1]; out = commandArgs(TRUE)[2]
map = c(gui_run="gui_run", gui_map="gui_map_zoom", gui_las="gui_las", gui_ground="gui_ground",
        gui_processing="gui_processing", gui_product="gui_product_pointmetrics",
        gui_product_treeid="gui_product_treeid", gui_product_qa="gui_product_qa",
        gui_aoi="gui_aoi_polygon", gui_progress="gui_progress", gui_finished="gui_finished")
for(nm in names(map)){
  im = image_read(file.path(shots, paste0(map[nm], ".png")))
  im = image_crop(im, "1484x942+8+0")
  image_write(im, file.path(out, paste0(nm, ".png")), format="png")
}

# Blank the "Recent session loaded from <path>" line in the Run tab picture,
# because that line shows the local folder of the program.
im_run = image_read(file.path(out, "gui_run.png"))
im_run_draw = image_draw(im_run)
rect(20, 622, 900, 648, col = "#10151a", border = NA)
dev.off()
image_write(im_run_draw, file.path(out, "gui_run.png"), format = "png")
