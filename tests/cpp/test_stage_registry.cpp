#include "fusion/batch/StageRegistry.h"
#include "test_assert.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

bool HasArg(const std::vector<std::string>& args, const std::string& arg) {
    return std::find(args.begin(), args.end(), arg) != args.end();
}

bool HasArgStartingWith(const std::vector<std::string>& args, const std::string& prefix) {
    for (const auto& a : args) {
        if (a.rfind(prefix, 0) == 0) return true;
    }
    return false;
}

} // namespace

// pipeline.exe can only run a tool that has an entry in the stage
// registry. densitymetrics was missing from it, so a pipeline that listed
// densitymetrics failed even though the tool itself worked. These checks
// confirm the registry lists all 10 stages under unique names and that the
// densitymetrics entry builds the right command line and output name.
int RunStageRegistryTests() {
    int failures = 0;
    std::cout << "StageRegistry tests\n";

    //1. the registry holds 10 stages, each with a unique name that
    //   FindStage can look up
    const auto& stages = fusion::batch::GetStageRegistry();
    CHECK(stages.size() == 10, failures);
    std::set<std::string> names;
    for (const auto& s : stages) {
        names.insert(s.name);
        CHECK(fusion::batch::FindStage(s.name) != nullptr, failures);
    }
    CHECK(names.size() == stages.size(), failures);

    //  - every stage that is passed the shared grid states its cell size, so
    //    pipeline can check that its edge cells are complete
    for (const auto& s : stages) {
        auto stageArgs = s.buildArgs("in", std::nullopt, "out", {{"gridorigin", "0,0"}});
        CHECK(HasArg(stageArgs, "/gridorigin:0,0") == (s.defaultCellSize > 0.0), failures);
    }
    CHECK(fusion::batch::FindStage("not_a_tool") == nullptr, failures);

    //2. densitymetrics is registered as a point-cloud-to-raster stage that
    //   accepts a ground DEM
    const auto* dm = fusion::batch::FindStage("densitymetrics");
    CHECK(dm != nullptr, failures);
    if (dm == nullptr) return failures;
    CHECK(dm->exeName == "densitymetrics.exe", failures);
    CHECK(dm->inputKind == fusion::batch::ArtifactKind::PointCloud, failures);
    CHECK(dm->outputKind == fusion::batch::ArtifactKind::Raster, failures);
    CHECK(dm->acceptsGround, failures);

    //3. with a DEM from an earlier groundfilter stage, the command line
    //   uses that DEM (not a forwarded /ground value), writes to the output
    //   folder, and forwards the options densitymetrics understands
    std::filesystem::path input = std::filesystem::path("tiles") / "tile_0001.laz";
    std::filesystem::path outputPath = std::filesystem::path("out") / "densitymetrics" / "tile_0001.tif";
    std::filesystem::path dem = std::filesystem::path("out") / "groundfilter" / "tile_0001.tif";
    std::unordered_map<std::string, std::string> options = {
        {"cellsize", "5"}
      , {"strata", "0,2,10,30"}
      , {"class", "1,2"}
      , {"ground", "forwarded_dem.tif"}
      , {"iterations", "5"}
    };

    auto args = dm->buildArgs(input, dem, outputPath, options);
    CHECK(!args.empty() && args[0] == input.string(), failures);
    CHECK(HasArg(args, "/outdir:" + outputPath.parent_path().string()), failures);
    CHECK(HasArg(args, "/ground:" + dem.string()), failures);
    CHECK(!HasArg(args, "/ground:forwarded_dem.tif"), failures);
    CHECK(HasArg(args, "/cellsize:5"), failures);
    CHECK(HasArg(args, "/strata:0,2,10,30"), failures);
    CHECK(HasArg(args, "/class:1,2"), failures);
    CHECK(!HasArgStartingWith(args, "/iterations"), failures);

    //4. with no earlier DEM, a forwarded /ground value is passed through
    auto args_no_dem = dm->buildArgs(input, std::nullopt, outputPath, options);
    CHECK(HasArg(args_no_dem, "/ground:forwarded_dem.tif"), failures);

    //5. densitymetrics names its output from the input file's name, so the
    //   pipeline must look for <stem>_densitymetrics.tif in the output folder
    auto resolved = dm->resolveOutputPath(input, outputPath);
    CHECK(resolved == outputPath.parent_path() / "tile_0001_densitymetrics.tif", failures);

    //6. stage-chain checks
    //  - canopymaxima writes a table, so treeseg after it must still be
    //    allowed: pipeline hands treeseg the canopy model, the most recent
    //    raster in the chain (this chain was once rejected)
    //  - chains with no raster before a raster-input stage are still rejected
    std::string chainError;
    CHECK(fusion::batch::ValidateStageChain({"canopymodel", "canopymaxima", "treeseg"}, chainError), failures);
    CHECK(fusion::batch::ValidateStageChain({"canopymodel", "canopymaxima"}, chainError), failures);
    CHECK(fusion::batch::ValidateStageChain({"groundfilter", "canopymodel", "treeseg"}, chainError), failures);
    CHECK(!fusion::batch::ValidateStageChain({"canopymaxima"}, chainError), failures);
    CHECK(!fusion::batch::ValidateStageChain({"filterdata", "treeseg"}, chainError), failures);
    CHECK(!fusion::batch::ValidateStageChain({"canopymodel", "nosuchstage"}, chainError), failures);
    CHECK(!fusion::batch::ValidateStageChain({}, chainError), failures);

    //  - a raster input accepts only raster-reading stages
    CHECK(fusion::batch::ValidateStageChain({"canopymaxima", "treeseg"}, chainError, true), failures);
    CHECK(fusion::batch::ValidateStageChain({"topometrics"}, chainError, true), failures);
    CHECK(!fusion::batch::ValidateStageChain({"canopymodel", "canopymaxima"}, chainError, true), failures);
    CHECK(!fusion::batch::ValidateStageChain({"gridmetrics"}, chainError, true), failures);

    //7. flag forwarding: /slope reaches canopymodel, /first reaches gridmetrics
    const auto* cm = fusion::batch::FindStage("canopymodel");
    const auto* gm = fusion::batch::FindStage("gridmetrics");
    CHECK(cm != nullptr, failures);
    CHECK(gm != nullptr, failures);
    if (cm && gm) {
        std::unordered_map<std::string, std::string> flagOpts = {{"slope", "true"}, {"first", "true"}};
        auto cmFlagArgs = cm->buildArgs(input, dem, outputPath, flagOpts);
        auto gmFlagArgs = gm->buildArgs(input, dem, outputPath, flagOpts);
        CHECK(HasArg(cmFlagArgs, "/slope"), failures);
        CHECK(HasArg(gmFlagArgs, "/first"), failures);
    }

    //8. /zmult, /zshift, /zmult_ground, /zshift_ground forwarding and double-transform prevention
    {
        std::unordered_map<std::string, std::string> zOpts = {
            {"zmult", "0.3048"}
          , {"zshift", "1.5"}
          , {"zmult_ground", "3.28084"}
          , {"zshift_ground", "-0.5"}
        };

        // Raster-input stages read outputs already produced by earlier stages,
        // so they must never receive /zmult or /zshift.
        for (const char* rasterStageName : {"canopymaxima", "topometrics", "treeseg"}) {
            const auto* spec = fusion::batch::FindStage(rasterStageName);
            CHECK(spec != nullptr, failures);
            if (spec) {
                auto stageArgs = spec->buildArgs(input, std::nullopt, outputPath, zOpts);
                CHECK(!HasArgStartingWith(stageArgs, "/zmult:"), failures);
                CHECK(!HasArgStartingWith(stageArgs, "/zshift:"), failures);
            }
        }

        // Point-cloud stages without /ground forward /zmult and /zshift.
        for (const char* pcStageName : {"filterdata", "thindata", "groundfilter"}) {
            const auto* spec = fusion::batch::FindStage(pcStageName);
            CHECK(spec != nullptr, failures);
            if (spec) {
                auto stageArgs = spec->buildArgs(input, std::nullopt, outputPath, zOpts);
                CHECK(HasArg(stageArgs, "/zmult:0.3048"), failures);
                CHECK(HasArg(stageArgs, "/zshift:1.5"), failures);
            }
        }

        // Stages accepting /ground forward user /zmult_ground and /zshift_ground
        // when no pipeline groundfilter DEM is supplied, and invert the DEM's
        // transform when fed a pipeline groundfilter DEM.
        for (const char* groundStageName : {"canopymodel", "gridmetrics", "densitymetrics"}) {
            const auto* spec = fusion::batch::FindStage(groundStageName);
            CHECK(spec != nullptr, failures);
            if (spec) {
                auto noDemArgs = spec->buildArgs(input, std::nullopt, outputPath, zOpts);
                CHECK(HasArg(noDemArgs, "/zmult:0.3048"), failures);
                CHECK(HasArg(noDemArgs, "/zshift:1.5"), failures);
                CHECK(HasArg(noDemArgs, "/zmult_ground:3.28084"), failures);
                CHECK(HasArg(noDemArgs, "/zshift_ground:-0.5"), failures);

                auto withDemArgs = spec->buildArgs(input, dem, outputPath, zOpts);
                CHECK(HasArg(withDemArgs, "/zmult:0.3048"), failures);
                CHECK(HasArg(withDemArgs, "/zshift:1.5"), failures);
                CHECK(!HasArg(withDemArgs, "/zmult_ground:3.28084"), failures);
                CHECK(!HasArg(withDemArgs, "/zshift_ground:-0.5"), failures);
                CHECK(HasArgStartingWith(withDemArgs, "/zmult_ground:"), failures);
                CHECK(HasArgStartingWith(withDemArgs, "/zshift_ground:"), failures);
            }
        }
    }

    //9. /gridorigin forwarding: all 5 point-to-raster stages forward it;
    //   point-to-point and raster-input stages do not
    {
        std::unordered_map<std::string, std::string> originOpts = {
            {"gridorigin", "12.5,37.25"}
        };
        for (const char* name : {"gridmetrics", "densitymetrics", "canopymodel", "groundfilter", "returndensity"}) {
            const auto* spec = fusion::batch::FindStage(name);
            CHECK(spec != nullptr, failures);
            if (spec) {
                auto argsWithOrigin = spec->buildArgs(input, std::nullopt, outputPath, originOpts);
                CHECK(HasArg(argsWithOrigin, "/gridorigin:12.5,37.25"), failures);
            }
        }
        for (const char* name : {"filterdata", "thindata", "canopymaxima", "topometrics", "treeseg"}) {
            const auto* spec = fusion::batch::FindStage(name);
            CHECK(spec != nullptr, failures);
            if (spec) {
                auto argsWithOrigin = spec->buildArgs(input, std::nullopt, outputPath, originOpts);
                CHECK(!HasArgStartingWith(argsWithOrigin, "/gridorigin"), failures);
            }
        }
    }

    if (failures == 0) std::cout << "  all passed\n";
    return failures;
}
