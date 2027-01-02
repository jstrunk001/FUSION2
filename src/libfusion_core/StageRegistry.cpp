#include "fusion/batch/StageRegistry.h"

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace fusion::batch {

// Forwards /name:<forwardedOptions[name]> into args, if the user passed it.
static void ForwardOption(std::vector<std::string>& args,
                           const std::unordered_map<std::string, std::string>& forwardedOptions,
                           const std::string& name) {
    auto it = forwardedOptions.find(name);
    if (it != forwardedOptions.end()) {
        args.push_back("/" + name + ":" + it->second);
    }
}

// Forwards a bare /name flag, if the user passed it (forwardedOptions stores
// flags as the literal value "true").
static void ForwardFlag(std::vector<std::string>& args,
                         const std::unordered_map<std::string, std::string>& forwardedOptions,
                         const std::string& name) {
    auto it = forwardedOptions.find(name);
    if (it != forwardedOptions.end() && it->second == "true") {
        args.push_back("/" + name);
    }
}

static void ForwardZOptionsWithGround(
    std::vector<std::string>& args,
    const std::unordered_map<std::string, std::string>& forwardedOptions,
    bool hasPipelineGroundDem) {
    ForwardOption(args, forwardedOptions, "zmult");
    ForwardOption(args, forwardedOptions, "zshift");
    if (!hasPipelineGroundDem) {
        ForwardOption(args, forwardedOptions, "zmult_ground");
        ForwardOption(args, forwardedOptions, "zshift_ground");
    } else {
        // groundDemPath was produced by an earlier groundfilter stage in this
        // pipeline, which already applied zmult and zshift to the DEM while
        // the tile's clip.laz is still in raw units (unless a filterdata or
        // thindata stage already transformed clip.laz, in which case pipeline
        // strips zmult/zshift from forwardedOptions). Invert the DEM's
        // transform via /zmult_ground and /zshift_ground so (pt.z - gz) is
        // computed in raw units before this stage applies zmult and zshift.
        double zm = 1.0;
        double zs = 0.0;
        bool hasZm = false;
        bool hasZs = false;
        if (auto it = forwardedOptions.find("zmult"); it != forwardedOptions.end() && !it->second.empty()) {
            zm = std::stod(it->second);
            hasZm = true;
        }
        if (auto it = forwardedOptions.find("zshift"); it != forwardedOptions.end() && !it->second.empty()) {
            zs = std::stod(it->second);
            hasZs = true;
        }
        if ((hasZm || hasZs) && zm != 0.0) {
            std::ostringstream mg, sg;
            mg << std::setprecision(17) << (1.0 / zm);
            sg << std::setprecision(17) << (-zs / zm);
            if (hasZm) args.push_back("/zmult_ground:" + mg.str());
            if (hasZs) args.push_back("/zshift_ground:" + sg.str());
        }
    }
}

static std::filesystem::path IdentityOutputPath(const std::filesystem::path&, const std::filesystem::path& outputPath) {
    return outputPath;
}

const std::vector<StageSpec>& GetStageRegistry() {
    static const std::vector<StageSpec> registry = [] {
        std::vector<StageSpec> stages;

        // gridmetrics: single-file mode names its own output from the input
        // file's stem ("<stem>_gridmetrics.tif") into /outdir -- it has no
        // exact-filename /output option, so resolveOutputPath predicts that
        // name instead of taking outputPath at face value. Always forced to
        // multiband so exactly one raster comes out per tile, matching every
        // other stage's one-artifact-per-tile model (singleband mode writes
        // one file per band, which doesn't fit that model).
        {
            StageSpec s;
            s.name = "gridmetrics";
            s.defaultCellSize = 10.0;
            s.exeName = "gridmetrics.exe";
            s.inputKind = ArtifactKind::PointCloud;
            s.outputKind = ArtifactKind::Raster;
            s.outputExt = ".tif";
            s.acceptsGround = true;
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>& groundDemPath,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/outdir:" + outputPath.parent_path().string());
                args.push_back("/output-mode:multiband");
                if (groundDemPath) {
                    args.push_back("/ground:" + groundDemPath->string());
                } else if (forwardedOptions.count("ground") > 0) {
                    // gridmetrics reads a ground raster that is in another
                    // coordinate system; /dtmcrs and /noautoz control how
                    ForwardOption(args, forwardedOptions, "ground");
                    ForwardOption(args, forwardedOptions, "dtmcrs");
                    ForwardFlag(args, forwardedOptions, "noautoz");
                }
                ForwardOption(args, forwardedOptions, "cellsize");
                ForwardOption(args, forwardedOptions, "gridorigin");
                ForwardOption(args, forwardedOptions, "minht");
                ForwardOption(args, forwardedOptions, "heightcut");
                ForwardOption(args, forwardedOptions, "outlier");
                ForwardOption(args, forwardedOptions, "class");
                ForwardOption(args, forwardedOptions, "return");
                ForwardFlag(args, forwardedOptions, "first");
                ForwardFlag(args, forwardedOptions, "nointensity");
                ForwardFlag(args, forwardedOptions, "zexact");
                ForwardOption(args, forwardedOptions, "zunits");
                ForwardOption(args, forwardedOptions, "strata");
                ForwardOption(args, forwardedOptions, "intstrata");
                ForwardZOptionsWithGround(args, forwardedOptions, groundDemPath.has_value());
                return args;
            };
            s.resolveOutputPath = [](const std::filesystem::path& primaryInput, const std::filesystem::path& outputPath) {
                return outputPath.parent_path() / (primaryInput.stem().string() + "_gridmetrics.tif");
            };
            stages.push_back(s);
        }

        // densitymetrics: LAS/LAZ -> height-stratified return-density raster stack.
        // Names its output from the input file's stem ("<stem>_densitymetrics.tif")
        // into /outdir, exactly like gridmetrics.
        {
            StageSpec s;
            s.name = "densitymetrics";
            s.defaultCellSize = 10.0;
            s.exeName = "densitymetrics.exe";
            s.inputKind = ArtifactKind::PointCloud;
            s.outputKind = ArtifactKind::Raster;
            s.outputExt = ".tif";
            s.acceptsGround = true;
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>& groundDemPath,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/outdir:" + outputPath.parent_path().string());
                if (groundDemPath) args.push_back("/ground:" + groundDemPath->string());
                else ForwardOption(args, forwardedOptions, "ground");
                ForwardOption(args, forwardedOptions, "cellsize");
                ForwardOption(args, forwardedOptions, "gridorigin");
                ForwardOption(args, forwardedOptions, "strata");
                ForwardOption(args, forwardedOptions, "class");
                ForwardOption(args, forwardedOptions, "return");
                ForwardOption(args, forwardedOptions, "nodata");
                ForwardZOptionsWithGround(args, forwardedOptions, groundDemPath.has_value());
                return args;
            };
            s.resolveOutputPath = [](const std::filesystem::path& primaryInput, const std::filesystem::path& outputPath) {
                return outputPath.parent_path() / (primaryInput.stem().string() + "_densitymetrics.tif");
            };
            stages.push_back(s);
        }

        // canopymodel: LAS/LAZ -> CHM raster.
        {
            StageSpec s;
            s.name = "canopymodel";
            s.defaultCellSize = 1.0;
            s.exeName = "canopymodel.exe";
            s.inputKind = ArtifactKind::PointCloud;
            s.outputKind = ArtifactKind::Raster;
            s.outputExt = ".tif";
            s.acceptsGround = true;
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>& groundDemPath,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/output:" + outputPath.string());
                if (groundDemPath) args.push_back("/ground:" + groundDemPath->string());
                else ForwardOption(args, forwardedOptions, "ground");
                ForwardOption(args, forwardedOptions, "cellsize");
                ForwardOption(args, forwardedOptions, "gridorigin");
                ForwardFlag(args, forwardedOptions, "slope");
                ForwardOption(args, forwardedOptions, "smooth");
                ForwardOption(args, forwardedOptions, "footprint");
                ForwardOption(args, forwardedOptions, "fill");
                ForwardOption(args, forwardedOptions, "fill-neighbors");
                ForwardOption(args, forwardedOptions, "class");
                ForwardOption(args, forwardedOptions, "return");
                ForwardZOptionsWithGround(args, forwardedOptions, groundDemPath.has_value());
                return args;
            };
            s.resolveOutputPath = IdentityOutputPath;
            stages.push_back(s);
        }

        // groundfilter: LAS/LAZ -> ground DEM raster.
        {
            StageSpec s;
            s.name = "groundfilter";
            s.defaultCellSize = 1.0;
            s.exeName = "groundfilter.exe";
            s.inputKind = ArtifactKind::PointCloud;
            s.outputKind = ArtifactKind::Raster;
            s.outputExt = ".tif";
            s.acceptsGround = false;
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>&,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/output-raster:" + outputPath.string());
                ForwardOption(args, forwardedOptions, "cellsize");
                ForwardOption(args, forwardedOptions, "gridorigin");
                ForwardOption(args, forwardedOptions, "class");
                ForwardOption(args, forwardedOptions, "return");
                ForwardOption(args, forwardedOptions, "zmult");
                ForwardOption(args, forwardedOptions, "zshift");
                return args;
            };
            s.resolveOutputPath = IdentityOutputPath;
            stages.push_back(s);
        }

        // returndensity: LAS/LAZ -> point density/return-ratio raster.
        {
            StageSpec s;
            s.name = "returndensity";
            s.defaultCellSize = 5.0;
            s.exeName = "returndensity.exe";
            s.inputKind = ArtifactKind::PointCloud;
            s.outputKind = ArtifactKind::Raster;
            s.outputExt = ".tif";
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>&,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/output:" + outputPath.string());
                ForwardOption(args, forwardedOptions, "cellsize");
                ForwardOption(args, forwardedOptions, "gridorigin");
                return args;
            };
            s.resolveOutputPath = IdentityOutputPath;
            stages.push_back(s);
        }

        // filterdata: LAS/LAZ -> filtered LAS/LAZ.
        {
            StageSpec s;
            s.name = "filterdata";
            s.exeName = "filterdata.exe";
            s.inputKind = ArtifactKind::PointCloud;
            s.outputKind = ArtifactKind::PointCloud;
            s.outputExt = ".laz";
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>&,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/output:" + outputPath.string());
                ForwardOption(args, forwardedOptions, "minz");
                ForwardOption(args, forwardedOptions, "maxz");
                ForwardOption(args, forwardedOptions, "return");
                ForwardOption(args, forwardedOptions, "class");
                ForwardOption(args, forwardedOptions, "zmult");
                ForwardOption(args, forwardedOptions, "zshift");
                return args;
            };
            s.resolveOutputPath = IdentityOutputPath;
            stages.push_back(s);
        }

        // thindata: LAS/LAZ -> spatially thinned LAS/LAZ.
        {
            StageSpec s;
            s.name = "thindata";
            s.exeName = "thindata.exe";
            s.inputKind = ArtifactKind::PointCloud;
            s.outputKind = ArtifactKind::PointCloud;
            s.outputExt = ".laz";
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>&,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/output:" + outputPath.string());
                ForwardOption(args, forwardedOptions, "cellsize");
                ForwardOption(args, forwardedOptions, "class");
                ForwardOption(args, forwardedOptions, "return");
                ForwardOption(args, forwardedOptions, "zmult");
                ForwardOption(args, forwardedOptions, "zshift");
                return args;
            };
            s.resolveOutputPath = IdentityOutputPath;
            stages.push_back(s);
        }

        // canopymaxima: CHM raster -> tree-top table (CSV).
        {
            StageSpec s;
            s.name = "canopymaxima";
            s.exeName = "canopymaxima.exe";
            s.inputKind = ArtifactKind::Raster;
            s.outputKind = ArtifactKind::Table;
            s.outputExt = ".csv";
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>&,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/output:" + outputPath.string());
                ForwardOption(args, forwardedOptions, "minht");
                ForwardOption(args, forwardedOptions, "method");
                ForwardOption(args, forwardedOptions, "mindist");
                ForwardOption(args, forwardedOptions, "window-a");
                ForwardOption(args, forwardedOptions, "window-b");
                return args;
            };
            s.resolveOutputPath = IdentityOutputPath;
            stages.push_back(s);
        }

        // topometrics: DEM raster -> slope/aspect/terrain metrics raster.
        // /cellsize is NOT forwarded verbatim because pipelines like
        // groundfilter,topometrics /cellsize:1 share /cellsize with the
        // point-to-raster stage; use /topocellsize to request aggregation
        // to coarser cells, mapped to topometrics's /cellsize here.
        {
            StageSpec s;
            s.name = "topometrics";
            s.exeName = "topometrics.exe";
            s.inputKind = ArtifactKind::Raster;
            s.outputKind = ArtifactKind::Raster;
            s.outputExt = ".tif";
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>&,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/output:" + outputPath.string());
                ForwardOption(args, forwardedOptions, "metrics");
                ForwardOption(args, forwardedOptions, "angle");
                ForwardOption(args, forwardedOptions, "tpiradius");
                if (auto it = forwardedOptions.find("topocellsize"); it != forwardedOptions.end()) {
                    args.push_back("/cellsize:" + it->second);
                }
                return args;
            };
            s.resolveOutputPath = IdentityOutputPath;
            stages.push_back(s);
        }

        // canopystats: CHM/CSM raster -> cell summary raster (max, mean,
        // stddev, rumple). On a pipeline raster input, /zmult and /zshift are
        // forwarded; when chained after an earlier raster-producing stage,
        // StagePlan strips zmult/zshift so heights are not transformed twice.
        {
            StageSpec s;
            s.name = "canopystats";
            s.exeName = "canopystats.exe";
            s.inputKind = ArtifactKind::Raster;
            s.outputKind = ArtifactKind::Raster;
            s.outputExt = ".tif";
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>&,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/output:" + outputPath.string());
                ForwardOption(args, forwardedOptions, "cellsize");
                ForwardOption(args, forwardedOptions, "nodata");
                ForwardOption(args, forwardedOptions, "zmult");
                ForwardOption(args, forwardedOptions, "zshift");
                ForwardOption(args, forwardedOptions, "threads");
                return args;
            };
            s.resolveOutputPath = IdentityOutputPath;
            stages.push_back(s);
        }

        // intensityimage: LAS/LAZ -> mean return intensity raster.
        {
            StageSpec s;
            s.name = "intensityimage";
            s.defaultCellSize = 1.0;
            s.exeName = "intensityimage.exe";
            s.inputKind = ArtifactKind::PointCloud;
            s.outputKind = ArtifactKind::Raster;
            s.outputExt = ".tif";
            s.acceptsGround = true;
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>& groundDemPath,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/output:" + outputPath.string());
                if (groundDemPath) args.push_back("/ground:" + groundDemPath->string());
                else ForwardOption(args, forwardedOptions, "ground");
                ForwardOption(args, forwardedOptions, "cellsize");
                ForwardOption(args, forwardedOptions, "gridorigin");
                ForwardOption(args, forwardedOptions, "minht");
                ForwardOption(args, forwardedOptions, "class");
                ForwardOption(args, forwardedOptions, "return");
                ForwardZOptionsWithGround(args, forwardedOptions, groundDemPath.has_value());
                return args;
            };
            s.resolveOutputPath = IdentityOutputPath;
            stages.push_back(s);
        }

        // treeseg: CHM raster -> crown-segment raster + crown-summary table.
        // The table's path is derived from the raster outputPath (same stem,
        // .csv extension) -- finalization special-cases this stage to also
        // concatenate that sibling table, since ArtifactKind models one
        // primary output per stage and treeseg genuinely produces two.
        {
            StageSpec s;
            s.name = "treeseg";
            s.exeName = "treeseg.exe";
            s.inputKind = ArtifactKind::Raster;
            s.outputKind = ArtifactKind::Raster;
            s.outputExt = ".tif";
            s.buildArgs = [](const std::filesystem::path& primaryInput,
                              const std::optional<std::filesystem::path>&,
                              const std::filesystem::path& outputPath,
                              const std::unordered_map<std::string, std::string>& forwardedOptions) {
                std::vector<std::string> args;
                args.push_back(primaryInput.string());
                args.push_back("/output-raster:" + outputPath.string());
                std::filesystem::path tablePath = outputPath;
                tablePath.replace_extension(".csv");
                args.push_back("/output-table:" + tablePath.string());
                ForwardOption(args, forwardedOptions, "minht");
                ForwardOption(args, forwardedOptions, "id-method");
                ForwardOption(args, forwardedOptions, "mindist");
                ForwardOption(args, forwardedOptions, "binsize");
                return args;
            };
            s.resolveOutputPath = IdentityOutputPath;
            stages.push_back(s);
        }

        return stages;
    }();

    return registry;
}

const StageSpec* FindStage(const std::string& name) {
    for (const auto& stage : GetStageRegistry()) {
        if (stage.name == name) return &stage;
    }
    return nullptr;
}

bool ValidateStageChain(const std::vector<std::string>& stageNames, std::string& errorOut, bool inputIsRaster) {
    if (stageNames.empty()) {
        errorOut = "Pipeline stage list is empty.";
        return false;
    }

    std::vector<const StageSpec*> stages;
    for (const auto& name : stageNames) {
        // a stage's results are filed under its name, so it can run only once
        if (std::count(stageNames.begin(), stageNames.end(), name) > 1) {
            errorOut = "Stage \"" + name + "\" is listed more than once; each stage can be used once in a chain.";
            return false;
        }
        const StageSpec* spec = fusion::batch::FindStage(name);
        if (!spec) {
            errorOut = "Unknown stage \"" + name + "\". Valid stages: gridmetrics, densitymetrics, canopymodel, "
                       "groundfilter, returndensity, filterdata, thindata, canopymaxima, topometrics, treeseg, "
                       "canopystats, intensityimage.";
            return false;
        }
        stages.push_back(spec);
    }

    // a raster input has no point cloud, so every stage must read a raster
    if (inputIsRaster) {
        for (const auto* stage : stages) {
            if (stage->inputKind != ArtifactKind::Raster) {
                errorOut = "The input is a raster, so every stage must read a raster (canopymaxima, topometrics, "
                           "treeseg, or canopystats) -- \"" + stage->name + "\" expects a point cloud.";
                return false;
            }
        }
        return true;
    }

    if (stages.front()->inputKind != ArtifactKind::PointCloud) {
        errorOut = "The first pipeline stage must consume a point cloud (gridmetrics, densitymetrics, canopymodel, "
                   "groundfilter, returndensity, filterdata, thindata, or intensityimage) -- \"" + stages.front()->name +
                   "\" expects a raster as input, and no raster exists yet at the start of a tile.";
        return false;
    }

    // a raster-input stage needs some earlier stage that produced a raster
    bool rasterAvailable = stages.front()->outputKind == ArtifactKind::Raster;
    for (size_t i = 1; i < stages.size(); ++i) {
        if (stages[i]->inputKind == ArtifactKind::Raster && !rasterAvailable) {
            errorOut = "\"" + stages[i]->name + "\" expects a raster input, but no earlier stage produces one.";
            return false;
        }
        if (stages[i]->outputKind == ArtifactKind::Raster) rasterAvailable = true;
    }

    return true;
}

} // namespace fusion::batch
