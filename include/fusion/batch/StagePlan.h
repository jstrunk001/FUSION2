#ifndef FUSION_BATCH_STAGEPLAN_H
#define FUSION_BATCH_STAGEPLAN_H

#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include "fusion/batch/PipelineState.h"
#include "fusion/batch/RunFolder.h"
#include "fusion/batch/StageRegistry.h"

namespace fusion::batch {

// The name of the first step of every tile: cutting the tile and its buffer
// out of the input.
inline const std::string kClipStage = "clip";

// One stage of a run, with everything that is the same for every tile.
struct PlannedStage {
    const StageSpec* spec{nullptr};
    std::string name;

    // What the stage reads: kClipStage or the name of an earlier stage.
    std::string source;

    // The earlier groundfilter stage whose surface it uses; empty if none.
    std::string groundSource;

    // True when the stage is given the user's /ground raster.
    bool usesGroundOption{false};

    // The option values this stage's arguments are built from. Without
    // /zmult and /zshift after a stage that already applied them to the points.
    std::unordered_map<std::string, std::string> options;

    // Every setting that affects this stage's output, including those of the
    // stages it reads, and the key that identifies them.
    SettingsMap settings;
    std::string settingsKey;
};

struct RunPlan {
    SettingsMap clipSettings;
    std::string clipKey;
    std::vector<PlannedStage> stages;

    // The settings_key of kClipStage or a stage; empty for a stage that is
    // not in the plan.
    std::string KeyOf(const std::string& stageName) const;
    const PlannedStage* Find(const std::string& stageName) const;
};

// Works out what each stage reads and which settings affect it. The stage
// list must have passed ValidateStageChain. clipSettings holds the tile grid,
// buffer and coordinate system settings. groundDescription identifies the
// /ground raster's content (path, size, modified time) and stands in for its
// path in the settings.
RunPlan PlanStages(const std::vector<std::string>& stageNames,
                   const std::unordered_map<std::string, std::string>& forwardedOptions,
                   const SettingsMap& clipSettings,
                   const std::string& groundDescription);

// Identifies a /ground raster, or a folder of them, by path, size and
// modified time.
std::string DescribeGround(const std::filesystem::path& groundPath);

// The key that identifies a set of settings.
std::string SettingsKey(const SettingsMap& settings);

// One setting whose value differs from the recorded run.
struct SettingChange {
    std::string name;
    std::string oldValue; // empty: was not set
    std::string newValue; // empty: is not set now
};

// Compares a plan with the results already recorded.
struct PlanComparison {
    bool isDifferent{false};
    std::vector<SettingChange> changes;
    // Stages with results from other settings, in plan order.
    std::vector<std::string> stages;
};

// Looks for finished results of the plan's stages that were made with other
// settings. recorded gives the settings behind each old key. isIgnored says
// which tiles will be redone anyway.
PlanComparison ComparePlan(const RunPlan& plan, const PipelineState& state,
                           const std::map<std::string, StageSettings>& recorded,
                           const std::function<bool(const std::string& tile)>& isIgnored);

} // namespace fusion::batch

#endif // FUSION_BATCH_STAGEPLAN_H
