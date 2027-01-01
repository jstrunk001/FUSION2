#include"PipelineCommand.hpp"

// The FUSION2 stages and options, in one place.
// Names, meanings, and defaults come from FUSION2's docs/reference/cli_options.qmd and the tools' own help.
// Which options a stage reads comes from FUSION2's src/libfusion_core/StageRegistry.cpp.
//
// To add a stage: add a row to pipelineStages(). To add an option: add a row to pipelineStageOptions()
// (read by stages) or pipelineRunOptions() (read by pipeline itself), and name it in the stages that read it.

namespace lazuli {

	const std::vector<PipelineStageSpec>& pipelineStages()
	{
		using A = PipelineArtifact;
		static const std::vector<PipelineStageSpec> stages = {
			{ "groundfilter", "Ground model",
				"Finds ground points and makes a ground elevation raster. Later stages subtract it from point elevations.",
				A::pointCloud, A::raster, false, true,
				{ {"cellsize", "1"}, {"class", ""}, {"return", ""}, {"zmult", "1"}, {"zshift", "0"} } },
			{ "canopymodel", "Canopy height model",
				"Makes a raster of the highest point in each cell, above ground when there is a ground model.",
				A::pointCloud, A::raster, true, false,
				{ {"cellsize", "1"}, {"smooth", "none"}, {"slope", ""}, {"class", ""}, {"return", ""}, {"zmult", "1"}, {"zshift", "0"},
					{"zmult_ground", "1"}, {"zshift_ground", "0"} } },
			{ "gridmetrics", "Point metrics",
				"Height, cover, and intensity metrics for each cell.",
				A::pointCloud, A::raster, true, false,
				{ {"cellsize", "10"}, {"minht", "2"}, {"heightcut", "same as minimum height"}, {"outlier", "none"}, {"strata", "none"},
					{"intstrata", "same as height strata"}, {"first", ""}, {"nointensity", ""}, {"zexact", ""}, {"zunits", "from the coordinate system"},
					{"class", ""}, {"return", ""}, {"zmult", "1"}, {"zshift", "0"}, {"zmult_ground", "1"}, {"zshift_ground", "0"} } },
			{ "densitymetrics", "Density by height layer",
				"Counts returns in each height layer, one band per layer.",
				A::pointCloud, A::raster, true, false,
				{ {"cellsize", "10"}, {"strata", "0.5,2,5,10,20"}, {"class", ""}, {"return", ""}, {"zmult", "1"}, {"zshift", "0"},
					{"zmult_ground", "1"}, {"zshift_ground", "0"} } },
			{ "returndensity", "Point density",
				"Point density and the proportion of each return type.",
				A::pointCloud, A::raster, false, false,
				{ {"cellsize", "5"} } },
			{ "filterdata", "Filter points",
				"Keeps points by elevation, class, or return number. Later stages read the filtered points.",
				A::pointCloud, A::pointCloud, false, false,
				{ {"minz", "none"}, {"maxz", "none"}, {"class", ""}, {"return", ""}, {"zmult", "1"}, {"zshift", "0"} } },
			{ "thindata", "Thin points",
				"Keeps one point per cell. Later stages read the thinned points.",
				A::pointCloud, A::pointCloud, false, false,
				{ {"cellsize", "1"}, {"class", ""}, {"return", ""}, {"zmult", "1"}, {"zshift", "0"} } },
			{ "canopymaxima", "Tree tops",
				"Lists tree tops found in the most recent raster, usually a canopy height model.",
				A::raster, A::table, false, false,
				{ {"minht", "2"}, {"window-a", "0.5"}, {"window-b", "0.05"} } },
			{ "treeseg", "Tree crowns",
				"Outlines tree crowns in the most recent raster, usually a canopy height model.",
				A::raster, A::raster, false, false,
				{ {"minht", "2"} } },
			{ "topometrics", "Slope and aspect",
				"Slope and aspect from the most recent raster, usually a ground model.",
				A::raster, A::raster, false, false,
				{} },
		};
		return stages;
	}

	const std::vector<PipelineOptionSpec>& pipelineStageOptions()
	{
		using K = PipelineOptionKind;
		static const std::vector<PipelineOptionSpec> options = {
			{ "cellsize", "Cell size", K::positive, "Width of an output cell, in the horizontal units of the data. Every stage in the chain uses the same value." },
			{ "minht", "Minimum height", K::number, "Lowest height that counts as canopy or as a tree, in output vertical units." },
			{ "heightcut", "Cover height", K::number, "Height above which a return counts as canopy cover, in output vertical units." },
			{ "outlier", "Height limits", K::numberList, "Lowest and highest height to use, such as -5,150. Points outside are left out.", 2 },
			{ "strata", "Height layers", K::numberList, "Heights that divide the layers, such as 0.5,2,5,10,20." },
			{ "intstrata", "Intensity layers", K::numberList, "Heights that divide the layers for intensity metrics." },
			{ "first", "First returns only", K::flag, "Use only first returns." },
			{ "nointensity", "Skip intensity metrics", K::flag, "Leave out the intensity metrics." },
			{ "zexact", "Do not round heights", K::flag, "Heights are normally rounded to 2 cm or 1/16 ft steps for speed. This keeps them exact." },
			{ "zunits", "Height units", K::choice, "Units of the output heights, used for rounding. Needed only when they differ from the coordinate system's unit.", 0, {"m", "ft"} },
			{ "smooth", "Smoothing window", K::integer, "Width in cells of the smoothing filter, such as 3." },
			{ "slope", "Heights across the slope", K::flag, "Measure height at a right angle to the ground slope." },
			{ "window-a", "Tree window, constant", K::number, "The search radius at height H is this value plus the one below times H." },
			{ "window-b", "Tree window, per height", K::number, "How much the search radius grows with each unit of height." },
			{ "minz", "Lowest elevation", K::number, "Points below this elevation are removed." },
			{ "maxz", "Highest elevation", K::number, "Points above this elevation are removed." },
			{ "class", "Point classes", K::text, "Classes to keep, such as 2,3,4,5 or 1-5. Put ~ first to remove classes instead: ~7,18. "
				"Use all to keep every class. Noise (7 and 18) is removed when this is empty." },
			{ "return", "Return numbers", K::text, "Returns to keep, such as 1 or 1,2, or one of first, last, only, intermediate. Empty keeps all." },
			{ "zmult", "Multiply heights by", K::number, "For example 0.3048 to turn feet into meters. Height limits apply after this." },
			{ "zshift", "Add to heights", K::number, "Added after the multiplication." },
			{ "zmult_ground", "Multiply ground model by", K::number, "For a ground model in other vertical units than the points, such as 3.28084 for a model in meters and points in feet." },
			{ "zshift_ground", "Add to ground model", K::number, "Added to ground elevations after the multiplication." },
		};
		return options;
	}

	const std::vector<PipelineOptionSpec>& pipelineRunOptions()
	{
		using K = PipelineOptionKind;
		static const std::vector<PipelineOptionSpec> options = {
			{ "merge", "Also write one file per raster", K::flag, "Besides the VRT over the tiles, write one GeoTIFF for the whole area. Slow and large for big areas." },
			{ "extent", "Area to process", K::numberList, "Left, bottom, right, top, such as 500000,4400000,520000,4420000. Empty uses the extent of the input.", 4 },
			{ "tileorigin", "Tile corner", K::numberList, "An x,y point that a tile corner falls on. Tiles keep the same names and places when files are added later.", 2 },
			{ "outcrs", "Output coordinate system", K::text, "An EPSG code such as EPSG:32610, a .prj file, or a raster whose system to use. Empty keeps the input's." },
			{ "incrs", "Input coordinate system", K::text, "Used in place of what the input files state. Needed when they state none." },
			{ "dtmcrs", "Ground model coordinate system", K::text, "Used in place of what the ground model states." },
			{ "noautoz", "Do not convert vertical units", K::flag, "Heights are normally converted when the coordinate systems have different vertical units." },
		};
		return options;
	}
}
