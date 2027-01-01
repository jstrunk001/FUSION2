#include "fusion/batch/PipelineState.h"
#include "test_assert.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

static std::string ReadAll(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

static void AppendText(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out << text;
}

// The state file must survive a crash at any moment: it only grows, the last
// line for a tile and stage counts, and a line that was cut off is ignored.
static int RunStateFileTests() {
    using fusion::batch::PipelineState;
    using fusion::batch::StageResult;
    using fusion::batch::StageStatus;
    int failures = 0;
    std::filesystem::path folder = std::filesystem::temp_directory_path() / "fusion2_pipeline_state_test";
    std::filesystem::create_directories(folder);
    std::filesystem::path path = folder / "pipeline_state.csv";
    std::filesystem::remove(path);

    //1. each change adds lines and leaves the earlier text as it was
    StageResult result;
    result.tile = "tile_0001";
    result.stage = "clip";
    result.status = StageStatus::Running;
    result.outputPath = "C:/a, \"b\"/clip.laz";
    result.settingsKey = "s1";
    result.inputKey = "i1";
    std::string before;
    {
        PipelineState state;
        CHECK(state.Load(path), failures);
        state.Record(result);
        before = ReadAll(path);
        result.status = StageStatus::Done;
        result.message = "line one\nline two";
        state.Record(result);
        std::string after = ReadAll(path);
        CHECK(after.size() > before.size() && after.compare(0, before.size(), before) == 0, failures);
        CHECK(!state.HasWriteError(), failures);
    }

    //2. the last line counts, and quoted text comes back unchanged
    {
        PipelineState state;
        CHECK(state.Load(path), failures);
        auto found = state.Find("tile_0001", "clip");
        CHECK(found.has_value(), failures);
        if (found) {
            CHECK(found->status == StageStatus::Done, failures);
            CHECK(found->outputPath == result.outputPath, failures);
            CHECK(found->settingsKey == "s1" && found->inputKey == "i1", failures);
            CHECK(found->message == "line one line two", failures);
        }
        CHECK(!state.Find("tile_0001", "gridmetrics").has_value(), failures);
    }

    //3. a last line cut off anywhere is ignored, and the next run's lines
    //   after it are read correctly
    //  - the cuts fall in a plain field, inside a quoted field, and just
    //    before the line break
    std::string whole = ReadAll(path);
    for (const std::string& cut : {std::string("tile_0002,cl"), std::string("tile_0002,clip,done,\"C:/a, b"),
                                   std::string("tile_0002,clip,done,x,0,t,t,s1,i1,")}) {
        {
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out << whole << cut;
        }
        PipelineState state;
        CHECK(state.Load(path), failures);
        CHECK(!state.Find("tile_0002", "clip").has_value(), failures);
        CHECK(state.Find("tile_0001", "clip").has_value(), failures);
        StageResult next = result;
        next.tile = "tile_0003";
        next.status = StageStatus::NoData;
        state.Record(next);
        next.tile = "tile_0002";
        next.status = StageStatus::Failed;
        state.Record(next);
        state.Close();

        PipelineState reread;
        CHECK(reread.Load(path), failures);
        auto third = reread.Find("tile_0003", "clip");
        auto second = reread.Find("tile_0002", "clip");
        CHECK(third && third->status == StageStatus::NoData, failures);
        CHECK(second && second->status == StageStatus::Failed, failures);
    }

    //4. columns are found by name, in any order and with unknown ones between
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << "extra,input_key,settings_key,stage,tile,status,message,output_path,exit_code,started_at,finished_at\r\n"
            << "?,i9,s9,clip,tile_0007,done,,p,0,a,b\r\n";
    }
    {
        PipelineState state;
        CHECK(state.Load(path), failures);
        auto found = state.Find("tile_0007", "clip");
        CHECK(found && found->inputKey == "i9" && found->settingsKey == "s9" && found->outputPath == "p", failures);
    }

    //5. a file in another layout is refused and left as it was
    std::string foreign = "tile,stage,status\ntile_0001,clip,done\n";
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << foreign;
    }
    {
        PipelineState state;
        CHECK(!state.Load(path), failures);
    }
    CHECK(ReadAll(path) == foreign, failures);

    //6. starting over keeps the earlier file under another name
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << whole;
    }
    {
        PipelineState state;
        CHECK(state.Load(path), failures);
        CHECK(state.StartOver(), failures);
        CHECK(!state.Find("tile_0001", "clip").has_value(), failures);
        CHECK(ReadAll(folder / "pipeline_state_previous.csv") == whole, failures);
    }

    //7. many tiles: looking up statuses does not slow down with the square
    //   of the tile count (the old code needed minutes for this)
    {
        PipelineState state;
        StageResult many = result;
        many.status = StageStatus::Failed;
        for (int tile_i = 0; tile_i < 200000; ++tile_i) {
            many.tile = "tile_" + std::to_string(tile_i);
            state.Record(many);
        }
        CHECK(state.TilesWithStatus(StageStatus::Failed).size() == 200000, failures);
        CHECK(state.TilesWithStatus(StageStatus::Done).empty(), failures);
    }
    return failures;
}

// pipeline joins each table stage's per-tile tables in the order
// PipelineState::ResultsForStage lists the tiles. That order was once the
// order tiles finished, so canopymaxima_all.csv and treeseg_table_all.csv
// held the same rows in a different order on every run. These checks
// confirm results come back in tile-number order however they were recorded.
int RunPipelineStateTests() {
    int failures = 0;
    std::cout << "PipelineState tests\n";

    //1. record results out of tile order, across two stages
    //  - no Load() call, so nothing is written to disk
    fusion::batch::PipelineState state;
    std::vector<std::string> finishOrder = {"tile_0010", "tile_0002", "tile_10000", "tile_0001", "tile_9999"};
    for (const auto& tile : finishOrder) {
        fusion::batch::StageResult result;
        result.tile = tile;
        result.stage = "canopymaxima";
        result.status = fusion::batch::StageStatus::Done;
        state.Record(result);
        result.stage = "canopymodel";
        state.Record(result);
    }

    //2. one stage's results come back in tile-number order
    //  - tile_10000 after tile_9999, which a plain text sort would reverse
    auto results = state.ResultsForStage("canopymaxima");
    std::vector<std::string> tiles;
    for (const auto& r : results) tiles.push_back(r.tile);
    std::vector<std::string> expected = {"tile_0001", "tile_0002", "tile_0010", "tile_9999", "tile_10000"};
    CHECK(tiles == expected, failures);

    //3. only the requested stage is returned
    bool allCanopymaxima = true;
    for (const auto& r : results) {
        if (r.stage != "canopymaxima") allCanopymaxima = false;
    }
    CHECK(allCanopymaxima, failures);
    CHECK(state.ResultsForStage("treeseg").empty(), failures);

    failures += RunStateFileTests();

    std::cout << (failures == 0 ? "  all passed\n" : ("  " + std::to_string(failures) + " failure(s)\n"));
    return failures;
}
