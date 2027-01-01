#include "fusion/batch/RunFolder.h"
#include "test_assert.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>

// Checks the files that describe a run in its processing folder (see
// docs/run_folder_format.md), fixed tile names, and the key that says which
// input files a tile was made from.
int RunRunFolderTests() {
    using namespace fusion::batch;
    int failures = 0;
    std::cout << "RunFolder tests\n";
    std::filesystem::path folder = std::filesystem::temp_directory_path() / "fusion2_run_folder_test";
    std::filesystem::create_directories(folder);

    //1. numbers and option values are written one way
    CHECK(FormatNumber(25.0) == "25", failures);
    CHECK(FormatNumber(-0.0) == "0", failures);
    CHECK(FormatNumber(5000000.0) == "5000000", failures);
    CHECK(FormatNumber(0.1) == "0.1", failures);
    CHECK(std::stod(FormatNumber(1023752.0200000001)) == 1023752.0200000001, failures);
    CHECK(NormalizeOptionValue("25.0") == NormalizeOptionValue("25"), failures);
    CHECK(NormalizeOptionValue("2.50,10.0") == "2.5,10", failures);
    CHECK(NormalizeOptionValue("C:/x.tif") == "C:/x.tif", failures);

    //2. run_info.json comes back as written
    RunInfo info;
    info.state = "running";
    info.startedAt = CurrentTimestamp();
    info.command = {"pipeline.exe", "/input:C:\\my data\\\"x\""};
    info.stages = {"clip", "canopymodel"};
    info.settings = {{"cellsize", "50"}};
    info.grid.minX = 0.1;
    info.grid.maxX = 1000.1;
    info.grid.tileSizeX = 250.0;
    info.grid.hasFixedTiles = true;
    info.crsWkt = "PROJCRS[\"a\"]";
    info.stageSettings["abc"] = {"canopymodel", {{"cellsize", "50"}, {"input of canopymodel", "clip"}}};
    std::string error;
    RunInfo copy;
    CHECK(WriteRunInfo(folder / "run_info.json", info, error), failures);
    CHECK(ReadRunInfo(folder / "run_info.json", copy), failures);
    CHECK(copy.state == info.state && copy.command == info.command && copy.stages == info.stages, failures);
    CHECK(copy.settings == info.settings && copy.crsWkt == info.crsWkt, failures);
    CHECK(copy.grid.minX == 0.1 && copy.grid.maxX == 1000.1 && copy.grid.tileSizeX == 250.0 && copy.grid.hasFixedTiles, failures);
    CHECK(copy.stageSettings.size() == 1 && copy.stageSettings["abc"].settings == info.stageSettings["abc"].settings, failures);
    CHECK(!std::filesystem::exists(folder / "run_info.json.partial"), failures);
    {
        std::ofstream out(folder / "broken.json", std::ios::trunc);
        out << "{\"format_version\": 1, \"state\": ";
    }
    CHECK(!ReadRunInfo(folder / "broken.json", copy), failures);
    {
        std::ofstream out(folder / "broken.json", std::ios::trunc);
        out << "{\"format_version\": 2}";
    }
    CHECK(!ReadRunInfo(folder / "broken.json", copy), failures);

    //3. fixed tiles: names and edges depend only on origin, size and position
    TileGridSpec small;
    small.hasFixedTiles = true;
    small.tileSizeX = 100.0;
    small.tileSizeY = 100.0;
    small.bufferDistance = 10.0;
    small.minX = 105.0;
    small.minY = -50.0;
    small.maxX = 300.0;
    small.maxY = 40.0;
    TileGridSpec large = small;
    large.minX = -120.0;
    large.maxY = 250.0;
    TileGridManager::SnapToFixedTiles(small);
    TileGridManager::SnapToFixedTiles(large);
    auto smallTiles = TileGridManager::GenerateTiles(small);
    auto largeTiles = TileGridManager::GenerateTiles(large);
    CHECK(smallTiles.size() == 4, failures); // columns 1-2, rows -1 and 0; 300 is an edge, not a new column
    CHECK(smallTiles[0].name == "tile_c0001_r-0001", failures);
    CHECK(smallTiles[0].minX == 100.0 && smallTiles[0].minY == -100.0 && smallTiles[0].maxX == 200.0, failures);
    for (const auto& tile : smallTiles) {
        bool isFound = false;
        for (const auto& other : largeTiles) {
            if (other.name == tile.name) isFound = other.minX == tile.minX && other.maxY == tile.maxY && other.bufferedMinX == tile.bufferedMinX;
        }
        CHECK(isFound, failures);
    }

    //4. a new input file changes the keys of the tiles it touches, and no others
    auto makeFile = [](const std::string& name, double minX, double minY, double maxX, double maxY) {
        InputFileFacts file;
        file.path = name;
        file.size = 100;
        file.modifiedTime = 5;
        file.isReadable = true;
        file.minX = minX;
        file.minY = minY;
        file.maxX = maxX;
        file.maxY = maxY;
        return file;
    };
    std::vector<InputFileFacts> files = {makeFile("b.laz", -120.0, -100.0, 95.0, 250.0)};
    auto keysBefore = BuildInputKeys(largeTiles, large, files);
    files.push_back(makeFile("a.laz", 215.0, 15.0, 280.0, 80.0));
    auto keysAfter = BuildInputKeys(largeTiles, large, files);
    std::set<std::string> changed;
    for (size_t tile_i = 0; tile_i < largeTiles.size(); ++tile_i) {
        if (keysBefore[tile_i] != keysAfter[tile_i]) changed.insert(largeTiles[tile_i].name);
    }
    CHECK(changed == std::set<std::string>({"tile_c0002_r0000"}), failures);
    //  - a tile reached only through its buffer is touched as well
    files.back().minX = 205.0;
    auto keysBuffer = BuildInputKeys(largeTiles, large, files);
    for (size_t tile_i = 0; tile_i < largeTiles.size(); ++tile_i) {
        if (largeTiles[tile_i].name == "tile_c0001_r0000") CHECK(keysBuffer[tile_i] != keysAfter[tile_i], failures);
    }
    //  - the order files are listed in does not matter, a new date does
    std::swap(files[0], files[1]);
    CHECK(BuildInputKeys(largeTiles, large, files) == keysBuffer, failures);
    files[0].modifiedTime = 6;
    CHECK(BuildInputKeys(largeTiles, large, files) != keysBuffer, failures);

    //5. input_files.csv: a damaged file stays damaged until it is read again
    std::filesystem::path logPath = folder / "input_files.csv";
    std::filesystem::remove(logPath);
    InputFileFacts file = makeFile("c, d.laz", 0.0, 0.0, 10.0, 10.0);
    file.pointCount = 50;
    {
        InputFileLog log;
        CHECK(log.Load(logPath), failures);
        log.RecordHeader(file);
        CHECK(!log.HasProblem(file), failures);
        log.RecordPointsRead(file, 20, "read stopped early");
        CHECK(log.HasProblem(file), failures);
    }
    {
        InputFileLog log;
        CHECK(log.Load(logPath), failures);
        log.RecordHeader(file);
        CHECK(log.HasProblem(file), failures);
        log.RecordPointsRead(file, 50, "");
        CHECK(!log.HasProblem(file), failures);
    }
    std::string text;
    int numRows = 0;
    ReadTextFile(logPath, text);
    ForEachCsvRow(text, [&](const std::vector<std::string>& fields) { ++numRows; CHECK(fields.size() == 9, failures); });
    CHECK(numRows == 4, failures); // header, ok, damaged, ok

    //6. a folder in use cannot be taken a second time
    FolderLock first;
    FolderLock second;
    CHECK(first.Acquire(folder), failures);
    CHECK(!second.Acquire(folder), failures);
    first.Release();
    CHECK(second.Acquire(folder), failures);

    std::cout << (failures == 0 ? "  all passed\n" : ("  " + std::to_string(failures) + " failure(s)\n"));
    return failures;
}
