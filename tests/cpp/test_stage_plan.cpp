#include "fusion/batch/StagePlan.h"
#include "test_assert.h"

#include <iostream>
#include <string>

// Checks that a stage's settings_key changes with the settings that affect
// the stage and with nothing else, and that changed settings are named.
int RunStagePlanTests() {
    using namespace fusion::batch;
    int failures = 0;
    std::cout << "StagePlan tests\n";
    SettingsMap clip = {{"tilesize", "100,100"}, {"buffer", "10"}};
    std::unordered_map<std::string, std::string> options = {{"cellsize", "50"}, {"minht", "2"}};

    //1. a later stage and options only it reads leave earlier keys alone
    RunPlan shortPlan = PlanStages({"groundfilter", "canopymodel"}, options, clip, "");
    auto moreOptions = options;
    moreOptions["window-a"] = "0.5";
    RunPlan longPlan = PlanStages({"groundfilter", "canopymodel", "canopymaxima"}, moreOptions, clip, "");
    CHECK(shortPlan.KeyOf("clip") == longPlan.KeyOf("clip"), failures);
    CHECK(shortPlan.KeyOf("groundfilter") == longPlan.KeyOf("groundfilter"), failures);
    CHECK(shortPlan.KeyOf("canopymodel") == longPlan.KeyOf("canopymodel"), failures);
    CHECK(longPlan.Find("canopymodel")->groundSource == "groundfilter", failures);
    CHECK(longPlan.Find("canopymaxima")->source == "canopymodel", failures);

    //2. a setting reaches the stages that use it, directly or through what they read
    auto otherMinht = moreOptions;
    otherMinht["minht"] = "3";
    RunPlan minhtPlan = PlanStages({"groundfilter", "canopymodel", "canopymaxima"}, otherMinht, clip, "");
    CHECK(minhtPlan.KeyOf("canopymodel") == longPlan.KeyOf("canopymodel"), failures);
    CHECK(minhtPlan.KeyOf("canopymaxima") != longPlan.KeyOf("canopymaxima"), failures);
    auto otherCell = moreOptions;
    otherCell["cellsize"] = "25";
    RunPlan cellPlan = PlanStages({"groundfilter", "canopymodel", "canopymaxima"}, otherCell, clip, "");
    CHECK(cellPlan.KeyOf("clip") == longPlan.KeyOf("clip"), failures);
    CHECK(cellPlan.KeyOf("canopymaxima") != longPlan.KeyOf("canopymaxima"), failures);
    otherCell["cellsize"] = "50.0";
    CHECK(PlanStages({"canopymodel"}, otherCell, clip, "").KeyOf("canopymodel") ==
          PlanStages({"canopymodel"}, moreOptions, clip, "").KeyOf("canopymodel"), failures);
    SettingsMap otherClip = clip;
    otherClip["buffer"] = "20";
    CHECK(PlanStages({"canopymodel"}, options, otherClip, "").KeyOf("canopymodel") !=
          PlanStages({"canopymodel"}, options, clip, "").KeyOf("canopymodel"), failures);

    //3. a stage put in between changes what the next one reads
    RunPlan filteredPlan = PlanStages({"filterdata", "canopymodel"}, options, clip, "");
    CHECK(filteredPlan.KeyOf("canopymodel") != PlanStages({"canopymodel"}, options, clip, "").KeyOf("canopymodel"), failures);

    //4. the ground raster counts by its content, and only where it is used
    auto withGround = options;
    withGround["ground"] = "C:/dtm.tif";
    RunPlan groundA = PlanStages({"returndensity", "canopymodel"}, withGround, clip, "dtm (1 bytes)");
    RunPlan groundB = PlanStages({"returndensity", "canopymodel"}, withGround, clip, "dtm (2 bytes)");
    CHECK(groundA.KeyOf("returndensity") == groundB.KeyOf("returndensity"), failures);
    CHECK(groundA.KeyOf("canopymodel") != groundB.KeyOf("canopymodel"), failures);
    CHECK(groundA.Find("canopymodel")->usesGroundOption, failures);
    CHECK(!PlanStages({"groundfilter", "canopymodel"}, withGround, clip, "dtm").Find("canopymodel")->usesGroundOption, failures);

    //5. /zmult is not applied again after a stage that applied it to the points
    auto scaled = options;
    scaled["zmult"] = "0.3048";
    RunPlan scaledPlan = PlanStages({"filterdata", "canopymodel"}, scaled, clip, "");
    CHECK(scaledPlan.Find("filterdata")->options.count("zmult") == 1, failures);
    CHECK(scaledPlan.Find("canopymodel")->options.count("zmult") == 0, failures);
    CHECK(scaledPlan.KeyOf("canopymodel") != filteredPlan.KeyOf("canopymodel"), failures);

    //6. the comparison names the changed setting with both values
    PipelineState state;
    StageResult result;
    result.tile = "tile_0001";
    result.stage = "canopymodel";
    result.status = StageStatus::Done;
    result.settingsKey = longPlan.KeyOf("canopymodel");
    state.Record(result);
    std::map<std::string, StageSettings> recorded;
    for (const auto& stage : longPlan.stages) recorded[stage.settingsKey] = {stage.name, stage.settings};
    CHECK(!ComparePlan(longPlan, state, recorded, {}).isDifferent, failures);
    PlanComparison comparison = ComparePlan(cellPlan, state, recorded, {});
    CHECK(comparison.isDifferent && comparison.changes.size() == 1, failures);
    if (!comparison.changes.empty()) {
        CHECK(comparison.changes[0].name == "cellsize", failures);
        CHECK(comparison.changes[0].oldValue == "50" && comparison.changes[0].newValue == "25", failures);
    }
    CHECK(!ComparePlan(cellPlan, state, recorded, [](const std::string&) { return true; }).isDifferent, failures);
    //  - a failed result holds nothing worth protecting
    result.status = StageStatus::Failed;
    state.Record(result);
    CHECK(!ComparePlan(cellPlan, state, recorded, {}).isDifferent, failures);

    //7. a stage listed twice is refused
    std::string error;
    CHECK(!ValidateStageChain({"filterdata", "canopymodel", "filterdata"}, error), failures);

    //8. canopystats strips zmult/zshift when chained after a raster-producing
    //   stage, keeps them on a raster input, and ignores threads in settings_key
    {
        auto zOpts = options;
        zOpts["zmult"] = "0.3048";
        zOpts["threads"] = "4";
        RunPlan chained = PlanStages({"canopymodel", "canopystats"}, zOpts, clip, "");
        CHECK(chained.Find("canopystats")->options.count("zmult") == 0, failures);
        RunPlan rasterStart = PlanStages({"canopystats"}, zOpts, clip, "");
        CHECK(rasterStart.Find("canopystats")->options.count("zmult") == 1, failures);
        auto zOpts8 = zOpts;
        zOpts8["threads"] = "8";
        RunPlan rasterStart8 = PlanStages({"canopystats"}, zOpts8, clip, "");
        CHECK(rasterStart.KeyOf("canopystats") == rasterStart8.KeyOf("canopystats"), failures);
    }

    //9. topometrics tracks metrics, angle, tpiradius, and topocellsize
    {
        auto topoBase = options;
        topoBase["metrics"] = "slope,aspect";
        RunPlan pBase = PlanStages({"topometrics"}, topoBase, clip, "");
        auto topoTpi = topoBase;
        topoTpi["metrics"] = "slope,tpi";
        CHECK(PlanStages({"topometrics"}, topoTpi, clip, "").KeyOf("topometrics") != pBase.KeyOf("topometrics"), failures);
        auto topoCell = topoBase;
        topoCell["topocellsize"] = "10";
        CHECK(PlanStages({"topometrics"}, topoCell, clip, "").KeyOf("topometrics") != pBase.KeyOf("topometrics"), failures);
        auto topoPlainCell = topoBase;
        topoPlainCell["cellsize"] = "1";
        CHECK(PlanStages({"topometrics"}, topoPlainCell, clip, "").KeyOf("topometrics") == pBase.KeyOf("topometrics"), failures);
    }

    std::cout << (failures == 0 ? "  all passed\n" : ("  " + std::to_string(failures) + " failure(s)\n"));
    return failures;
}
