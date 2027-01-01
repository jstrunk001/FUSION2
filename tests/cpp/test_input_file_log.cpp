// Tests for telling a damaged point file from a normal end of file, and for
// the log of input file conditions behind input_files.csv and exit code 2.
#include "fusion/batch/TilePointSource.h"
#include "fusion/lidar/InputFileLog.h"
#include "fusion/lidar/LASPointCloud.h"
#include "fusion/lidar/MergedPointCloudReader.h"
#include "test_assert.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

using fusion::lidar::InputFileLog;
using fusion::lidar::InputFileRecord;
using fusion::lidar::InputFileStatus;
using fusion::lidar::LASHeaderInfo;
using fusion::lidar::LASReader;
using fusion::lidar::LASWriter;
using fusion::lidar::PointRecord;

constexpr uint64_t kPointCount = 120000; // more than two 50,000-point LAZ chunks

std::filesystem::path ScratchPath(const std::string& name) {
    return std::filesystem::temp_directory_path() / ("fusion_tests_input_" + name);
}

// A file of kPointCount points in a 100 x 120 m area of UTM zone 10.
void WritePoints(const std::filesystem::path& path) {
    LASHeaderInfo header;
    header.pointFormat = 1;
    header.xOffset = 500000.0;
    header.yOffset = 5000000.0;
    header.minX = 500000.0;
    header.maxX = 500099.9;
    header.minY = 5000000.0;
    header.maxY = 5000119.9;
    header.maxZ = 50.0;
    header.pointCount = kPointCount;
    LASWriter writer;
    writer.Open(path, header);
    for (uint64_t point_i = 0; point_i < kPointCount; ++point_i) {
        PointRecord pt;
        pt.x = 500000.0 + 0.1 * static_cast<double>(point_i % 1000);
        pt.y = 5000000.0 + 0.001 * static_cast<double>(point_i);
        pt.z = static_cast<double>((point_i * 7919) % 5000) * 0.01;
        writer.WritePoint(pt);
    }
    writer.Close();
}

// Copies the first part of a file, given as a fraction of its length.
void CutFile(const std::filesystem::path& source, const std::filesystem::path& target, double fraction) {
    std::ifstream in(source, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(static_cast<double>(bytes.size()) * fraction));
}

uint64_t CountPoints(LASReader& reader) {
    uint64_t count = 0;
    PointRecord pt;
    while (reader.ReadNextPoint(pt)) {
        ++count;
    }
    return count;
}

InputFileRecord FindRecord(const std::filesystem::path& path) {
    for (const InputFileRecord& record : InputFileLog::Instance().Files()) {
        if (record.path == path) {
            return record;
        }
    }
    return InputFileRecord();
}

std::string ReadText(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

fusion::lidar::Reprojection ToGeographic() {
    std::string error;
    fusion::lidar::Reprojection spec;
    spec.sourceOverride = fusion::crs::CoordRef::FromText("EPSG:32610", error);
    spec.target = fusion::crs::CoordRef::FromText("EPSG:5070", error);
    return spec;
}

int TestReader() {
    int failures = 0;
    for (const std::string& extension : {std::string(".laz"), std::string(".las")}) {
        std::filesystem::path whole = ScratchPath("whole" + extension);
        std::filesystem::path half = ScratchPath("half" + extension);
        WritePoints(whole);
        CutFile(whole, half, 0.5);

        // 1. a whole file ends normally, also on a second pass
        InputFileLog::Instance().Clear();
        LASReader reader;
        CHECK(reader.Open(whole), failures);
        CHECK(reader.IsFileLengthPlausible(), failures);
        CHECK(FindRecord(whole).status == InputFileStatus::Ok && !FindRecord(whole).isReadAttempted, failures);
        for (int pass_i = 0; pass_i < 2; ++pass_i) {
            CHECK(CountPoints(reader) == kPointCount, failures);
            CHECK(reader.GetReadSummary().isFinished && !reader.GetReadSummary().isDamaged, failures);
            reader.Rewind();
        }
        CHECK(InputFileLog::Instance().ProblemCount() == 0, failures);
        CHECK(FindRecord(whole).pointsRead == kPointCount, failures);

        // 2. a half-length file is damaged, with the same count as stored,
        //    converted, and after a rewind
        CHECK(reader.Open(half), failures);
        CHECK(!reader.IsFileLengthPlausible(), failures);
        uint64_t readCount = CountPoints(reader);
        LASReader::ReadSummary summary = reader.GetReadSummary();
        CHECK(readCount > 0 && readCount < kPointCount, failures);
        CHECK(summary.isDamaged && summary.pointsRead == readCount, failures);
        CHECK(summary.pointsExpected == kPointCount && !summary.message.empty(), failures);
        CHECK(FindRecord(half).status == InputFileStatus::Damaged, failures);
        CHECK(InputFileLog::Instance().ProblemCount() == 1, failures);
        reader.Rewind();
        CHECK(CountPoints(reader) == readCount, failures);
        std::string message;
        CHECK(reader.SetReprojection(ToGeographic(), message), failures);
        CHECK(CountPoints(reader) == readCount, failures);
        CHECK(reader.GetReadSummary().isDamaged, failures);

        // 3. so is a read limited to an extent, which has to pass the cut
        InputFileLog::Instance().Clear();
        CHECK(reader.Open(half), failures);
        reader.ReadPointsInExtent(500000.0, 5000000.0, 500010.0, 5000010.0, [](const PointRecord&) {});
        CHECK(FindRecord(half).status == InputFileStatus::Damaged, failures);

        // 4. points that cannot be converted are left out, and are not damage
        InputFileLog::Instance().Clear();
        CHECK(reader.Open(whole), failures);
        fusion::lidar::Reprojection spec = ToGeographic();
        std::string error;
        spec.sourceOverride = fusion::crs::CoordRef::FromText("EPSG:4326", error);
        if (reader.SetReprojection(spec, message)) {
            uint64_t keptCount = CountPoints(reader);
            CHECK(keptCount < kPointCount && reader.ReprojectionFailures() > 0, failures);
            CHECK(!reader.GetReadSummary().isDamaged, failures);
            CHECK(reader.GetReadSummary().pointsRead == kPointCount, failures);
        }
        reader.Close();
    }
    return failures;
}

int TestMergedReader() {
    int failures = 0;
    InputFileLog::Instance().Clear();
    std::filesystem::path whole = ScratchPath("whole.laz");
    std::filesystem::path empty = ScratchPath("empty.laz");
    std::filesystem::path noise = ScratchPath("noise.laz");
    std::ofstream(empty, std::ios::binary | std::ios::trunc).close();
    std::ofstream(noise, std::ios::binary | std::ios::trunc) << std::string(5000, 'q');

    // 1. bad files before and after a good one are skipped and named
    fusion::lidar::MergedPointCloudReader merged;
    CHECK(merged.Open({empty, whole, noise}), failures);
    CHECK(merged.GetPointCount() == kPointCount, failures);
    uint64_t count = 0;
    PointRecord pt;
    while (merged.ReadNextPoint(pt)) {
        ++count;
    }
    CHECK(count == kPointCount, failures);
    CHECK(InputFileLog::Instance().IsUnreadable(empty), failures);
    CHECK(InputFileLog::Instance().IsUnreadable(noise), failures);
    CHECK(!InputFileLog::Instance().IsUnreadable(whole), failures);

    // 2. with only bad files there is nothing to read
    CHECK(!merged.Open({empty, noise}), failures);
    return failures;
}

int TestTileReading() {
    int failures = 0;
    std::filesystem::path folder = ScratchPath("tiles");
    std::filesystem::create_directories(folder / "split");
    std::filesystem::path half = folder / "half.laz";
    CutFile(ScratchPath("whole.laz"), half, 0.5);

    // two tiles sharing the damaged file, so it is read through a split file
    std::vector<fusion::batch::TileInfo> tiles(2);
    for (size_t tile_i = 0; tile_i < tiles.size(); ++tile_i) {
        tiles[tile_i].name = "tile_" + std::to_string(tile_i);
        tiles[tile_i].bufferedMinX = 500000.0 + 50.0 * static_cast<double>(tile_i);
        tiles[tile_i].bufferedMaxX = tiles[tile_i].bufferedMinX + 50.0;
        tiles[tile_i].bufferedMinY = 5000000.0;
        tiles[tile_i].bufferedMaxY = 5000120.0;
    }
    for (bool isSplit : {true, false}) {
        InputFileLog::Instance().Clear();
        std::vector<fusion::batch::InputFileInfo> files = fusion::batch::ScanInputFiles(folder);
        std::string error;
        std::vector<fusion::batch::TileInfo> blockTiles = tiles;
        if (isSplit) {
            CHECK(fusion::batch::SplitInputsForTiles(blockTiles, files, {true, true}, folder / "split", 2, error), failures);
        }
        CHECK(fusion::batch::ForEachTilePoint(blockTiles[0], folder, nullptr, [](const PointRecord&) {}), failures);
        fusion::batch::RemoveSplitFiles(blockTiles);
        InputFileRecord record = FindRecord(half);
        CHECK(record.status == InputFileStatus::Damaged, failures);
        CHECK(record.pointsRead > 0 && record.pointsRead < record.pointsExpected, failures);
    }
    return failures;
}

int TestLogFiles() {
    int failures = 0;
    InputFileLog& log = InputFileLog::Instance();
    log.Clear();
    CHECK(log.FinishRun(0) == 0, failures);

    // 1. the worst status wins, from several threads at once
    std::vector<std::thread> workers;
    for (int worker_i = 0; worker_i < 8; ++worker_i) {
        workers.emplace_back([worker_i]() {
            for (int report_i = 0; report_i < 200; ++report_i) {
                InputFileRecord record;
                record.path = "file_" + std::to_string(report_i % 10) + ", a.laz";
                record.pointsExpected = 100;
                record.pointsRead = 100;
                record.isReadAttempted = true;
                if (worker_i == 3 && report_i == 57) {
                    record.status = InputFileStatus::Damaged;
                    record.pointsRead = 40;
                    record.message = "cut \"short\"";
                }
                InputFileLog::Instance().Report(record);
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    CHECK(log.Files().size() == 10 && log.ProblemCount() == 1, failures);
    CHECK(log.FinishRun(0) == 2, failures);
    CHECK(log.FinishRun(1) == 1, failures);

    // 2. a whole file, with the field that holds a comma quoted
    std::filesystem::path csvPath = ScratchPath("input_files.csv");
    CHECK(log.WriteCsv(csvPath), failures);
    std::string text = ReadText(csvPath);
    CHECK(text.rfind("path,status,points_expected,points_read,min_x,min_y,max_x,max_y,message\n", 0) == 0, failures);
    CHECK(text.find("\"file_7, a.laz\",damaged,100,40,,,,,\"cut \"\"short\"\"\"\n") != std::string::npos, failures);

    // 3. appending: only changes are added, after repairing a cut-off line,
    //    and a file whose header alone was read is left out
    std::filesystem::path grownPath = ScratchPath("input_files_grown.csv");
    std::filesystem::remove(grownPath);
    CHECK(log.AppendCsv(grownPath), failures);
    size_t sizeAfterFirst = ReadText(grownPath).size();
    CHECK(log.AppendCsv(grownPath), failures);
    CHECK(ReadText(grownPath).size() == sizeAfterFirst, failures);
    std::ofstream(grownPath, std::ios::binary | std::ios::app) << "half a li";
    InputFileRecord late;
    late.path = "late.laz";
    log.Report(late);
    late.path = "gone.laz";
    late.status = InputFileStatus::Unreadable;
    log.Report(late);
    CHECK(log.AppendCsv(grownPath), failures);
    text = ReadText(grownPath);
    CHECK(text.find("half a li\ngone.laz,unreadable,0,0,,,,,\n") != std::string::npos, failures);
    CHECK(text.find("late.laz") == std::string::npos, failures);
    log.Clear();
    return failures;
}

} // namespace

int RunInputFileLogTests() {
    std::cout << "Input file log tests\n";
    int failures = 0;
    failures += TestReader();
    failures += TestMergedReader();
    failures += TestTileReading();
    failures += TestLogFiles();
    std::cout << "  " << failures << " failure(s)\n";
    return failures;
}
