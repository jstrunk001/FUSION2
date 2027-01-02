#include "fusion/batch/StagePlan.h"

#include <algorithm>
#include <optional>
#include <set>

#include "fusion/batch/BatchPipeline.h"

namespace fusion::batch {

std::string SettingsKey(const SettingsMap& settings) {
    std::string text;
    for (const auto& [name, value] : settings) text += name + "=" + value + "\n";
    return HashText(text);
}

std::string RunPlan::KeyOf(const std::string& stageName) const {
    if (stageName == kClipStage) return clipKey;
    const PlannedStage* stage = Find(stageName);
    return stage ? stage->settingsKey : std::string();
}

const PlannedStage* RunPlan::Find(const std::string& stageName) const {
    for (const auto& stage : stages) {
        if (stage.name == stageName) return &stage;
    }
    return nullptr;
}

// The name in a "/name:value" or "/name" argument; empty for a plain path.
static std::string ArgumentName(const std::string& argument) {
    if (argument.empty() || argument[0] != '/') return "";
    size_t colon = argument.find(':');
    return argument.substr(1, colon == std::string::npos ? std::string::npos : colon - 1);
}

RunPlan PlanStages(const std::vector<std::string>& stageNames,
                   const std::unordered_map<std::string, std::string>& forwardedOptions,
                   const SettingsMap& clipSettings,
                   const std::string& groundDescription) {
    RunPlan plan;
    plan.clipSettings = clipSettings;
    plan.clipKey = SettingsKey(clipSettings);

    // what the next stage would read, updated as the chain is walked
    std::string latestPoints = kClipStage;
    std::string latestRaster = kClipStage;
    std::string groundStage;
    auto options = forwardedOptions;

    for (const auto& stageName : stageNames) {
        PlannedStage stage;
        stage.spec = FindStage(stageName);
        stage.name = stageName;
        stage.options = options;

        // 1. what the stage reads
        stage.source = stage.spec->inputKind == ArtifactKind::PointCloud ? latestPoints : latestRaster;
        if (stage.spec->acceptsGround) stage.groundSource = groundStage;

        // Avoid double-applying zmult/zshift when a raster-reading stage like
        // canopystats consumes a raster written by an earlier pipeline stage.
        if (stage.spec->inputKind == ArtifactKind::Raster && stage.source != kClipStage) {
            stage.options.erase("zmult");
            stage.options.erase("zshift");
        }

        // 2. which options it is given
        //  - its own argument builder is asked, so an option added to a stage
        //    is always part of the stage's settings
        std::optional<std::filesystem::path> groundPath;
        if (!stage.groundSource.empty()) groundPath = "ground";
        for (const auto& argument : stage.spec->buildArgs("input", groundPath, "output", stage.options)) {
            std::string optionName = ArgumentName(argument);
            if (optionName == "cellsize" && stage.name == "topometrics" && stage.options.count("topocellsize") > 0) {
                optionName = "topocellsize";
            }
            auto option = stage.options.find(optionName);
            if (option == stage.options.end()) continue;
            if (optionName == "threads") continue; // performance only; does not change stage outputs
            if (optionName == "ground") {
                if (groundPath) continue;
                stage.usesGroundOption = true;
                stage.settings[optionName] = groundDescription;
            } else {
                stage.settings[optionName] = NormalizeOptionValue(option->second);
            }
        }

        // 3. the settings of everything it reads
        for (const std::string& readStage : {stage.source, stage.groundSource}) {
            if (readStage.empty()) continue;
            const SettingsMap& readSettings = readStage == kClipStage ? clipSettings : plan.Find(readStage)->settings;
            stage.settings.insert(readSettings.begin(), readSettings.end());
        }
        stage.settings["input of " + stageName] = stage.source;
        if (!stage.groundSource.empty()) stage.settings["ground of " + stageName] = stage.groundSource;
        stage.settingsKey = SettingsKey(stage.settings);

        // 4. what it leaves for the stages after it
        if (stage.spec->outputKind == ArtifactKind::Raster) latestRaster = stageName;
        if (stageName == "groundfilter") groundStage = stageName;
        if (stage.spec->outputKind == ArtifactKind::PointCloud) {
            latestPoints = stageName;
            options.erase("zmult");
            options.erase("zshift");
        }
        plan.stages.push_back(std::move(stage));
    }
    return plan;
}

std::string DescribeGround(const std::filesystem::path& groundPath) {
    // 1. one raster
    std::error_code ec;
    if (!std::filesystem::is_directory(groundPath, ec)) {
        InputFileFacts facts = DescribeInputFile(groundPath);
        return facts.path.u8string() + " (" + std::to_string(facts.size) + " bytes, id "
               + HashText(std::to_string(facts.modifiedTime)) + ")";
    }

    // 2. a folder of rasters: every file counts
    std::vector<std::string> identities;
    for (const auto& entry : std::filesystem::directory_iterator(groundPath)) {
        if (!entry.is_regular_file() || !IsRasterFileExtension(entry.path().extension().string())) continue;
        InputFileFacts facts = DescribeInputFile(entry.path());
        identities.push_back(facts.path.u8string() + "|" + std::to_string(facts.size) + "|" + std::to_string(facts.modifiedTime) + "\n");
    }
    std::sort(identities.begin(), identities.end());
    std::string all;
    for (const auto& identity : identities) all += identity;
    return std::filesystem::absolute(groundPath).lexically_normal().u8string() + " ("
           + std::to_string(identities.size()) + " rasters, id " + HashText(all) + ")";
}

PlanComparison ComparePlan(const RunPlan& plan, const PipelineState& state,
                           const std::map<std::string, StageSettings>& recorded,
                           const std::function<bool(const std::string& tile)>& isIgnored) {
    PlanComparison comparison;

    // 1. find the old keys among the finished results of each stage
    std::map<std::string, std::set<std::string>> oldKeys;
    state.ForEachResult([&](const StageResult& result) {
        if (result.status != StageStatus::Done && result.status != StageStatus::NoData) return;
        std::string currentKey = plan.KeyOf(result.stage);
        if (currentKey.empty() || result.settingsKey == currentKey) return;
        if (isIgnored && isIgnored(result.tile)) return;
        oldKeys[result.stage].insert(result.settingsKey);
    });
    comparison.isDifferent = !oldKeys.empty();

    // 2. name the settings that differ
    std::map<std::string, SettingChange> changes;
    auto compareStage = [&](const std::string& stageName, const SettingsMap& newSettings) {
        auto found = oldKeys.find(stageName);
        if (found == oldKeys.end()) return;
        comparison.stages.push_back(stageName);
        for (const auto& oldKey : found->second) {
            auto old = recorded.find(oldKey);
            if (old == recorded.end()) continue;
            const SettingsMap& oldSettings = old->second.settings;
            for (const auto& [name, oldValue] : oldSettings) {
                auto current = newSettings.find(name);
                std::string newValue = current == newSettings.end() ? std::string() : current->second;
                if (newValue != oldValue) changes[name] = {name, oldValue, newValue};
            }
            for (const auto& [name, newValue] : newSettings) {
                if (oldSettings.count(name) == 0) changes[name] = {name, "", newValue};
            }
        }
    };
    compareStage(kClipStage, plan.clipSettings);
    for (const auto& stage : plan.stages) compareStage(stage.name, stage.settings);
    for (const auto& [name, change] : changes) comparison.changes.push_back(change);
    return comparison;
}

} // namespace fusion::batch
