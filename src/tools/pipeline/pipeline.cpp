// pipeline.cpp : Multi-tool batch pipeline orchestrator for FUSION2
//
// Tiles/buffers the input point cloud once, then -- per tile -- chains any
// of the registered tools (see fusion/batch/StageRegistry.h) by spawning
// each one's already-built .exe as a child process. Each stage's per-tile
// output lands in a _processing/<tile>/ subfolder, which doubles as both
// the interim product and the resumable state; the files described in
// docs/run_folder_format.md track every tile and stage, so a rerun skips
// finished work and other programs can show progress.
//
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/ParseUtil.h"
#include "fusion/batch/BatchPipeline.h"
#include "fusion/batch/TilePointSource.h"
#include "fusion/batch/StatusMessenger.h"
#include "fusion/batch/ProcessRunner.h"
#include "fusion/batch/StageRegistry.h"
#include "fusion/batch/PipelineState.h"
#include "fusion/batch/RunFolder.h"
#include "fusion/batch/StagePlan.h"
#include "fusion/cli/CrsOptions.h"
#include "fusion/cli/InputCheckOptions.h"
#include "fusion/crs/LasCrs.h"
#include "fusion/raster/GDALRaster.h"
#include "fusion/lidar/InputFileLog.h"
#include "fusion/lidar/InputResolver.h"
#include "fusion/lidar/LASPointCloud.h"

#include <iostream>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <optional>
#include <filesystem>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <windows.h>
#include <shellapi.h>

using fusion::batch::ArtifactKind;
using fusion::batch::StageSpec;
using fusion::batch::StageStatus;
using fusion::batch::StageResult;
using fusion::batch::InputFileFacts;
using fusion::batch::PlannedStage;
using fusion::batch::kClipStage;

// Exit codes, as listed in docs/run_folder_format.md.
static constexpr int kExitOk = 0;
static constexpr int kExitCouldNotRun = 1;
static constexpr int kExitHadFailures = 2;
static constexpr int kExitStopped = 3;

// Splits a comma-separated option value into a trimmed list, e.g. the
// /pipeline or /tiles argument.
static std::vector<std::string> SplitCommaList(const std::string& str) {
    std::vector<std::string> values;
    std::stringstream ss(str);
    std::string item;
    while (std::getline(ss, item, ',')) {
        if (!item.empty()) values.push_back(item);
    }
    return values;
}

// Every option/flag name pipeline.exe forwards verbatim into whichever
// stage's own main() understands it -- see StageRegistry's per-stage
// BuildArgs for which subset each tool actually reads.
static const std::vector<std::string> kForwardableOptions = {
    "cellsize", "minht", "heightcut", "outlier", "class", "strata", "intstrata",
    "ground", "window-a", "window-b", "smooth", "footprint", "fill", "fill-neighbors",
    "minz", "maxz", "return", "zmult", "zshift", "zmult_ground", "zshift_ground",
    "zunits", "dtmcrs", "metrics", "angle", "tpiradius", "topocellsize", "nodata", "threads"
};
static const std::vector<std::string> kForwardableFlags = {
    "first", "nointensity", "slope", "zexact", "noautoz"
};

static std::unordered_map<std::string, std::string> BuildForwardedOptions(const fusion::cli::ArgumentParser& parser) {
    std::unordered_map<std::string, std::string> forwarded;
    for (const auto& name : kForwardableOptions) {
        if (auto val = parser.GetOption(name)) {
            forwarded[name] = *val;
        }
    }
    for (const auto& name : kForwardableFlags) {
        if (parser.HasFlag(name)) {
            forwarded[name] = "true";
        }
    }
    // ArgumentParser stores bare /fill or /smooth (with no :value) as flags.
    if (parser.HasFlag("fill") && forwarded.count("fill") == 0) {
        forwarded["fill"] = "5.0";
    }
    if (parser.HasFlag("smooth") && forwarded.count("smooth") == 0) {
        forwarded["smooth"] = "3";
    }
    return forwarded;
}

// What cutting one tile out of the input produced.
struct ClipOutcome {
    StageStatus status{StageStatus::Failed};
    std::string message;
};

// The coordinate system work of a point cloud run, settled before tiling.
struct PointCrsPlan {
    fusion::lidar::Reprojection reprojection; // active when any input is converted
    fusion::crs::CoordRef outputCrs;          // empty when no input declares one
};

// The header of a tile clip: the first input file's, changed so that it
// describes the points that go into the clip.
static fusion::lidar::LASHeaderInfo MakeClipHeader(const fusion::lidar::LASHeaderInfo& firstInput,
                                                   const fusion::batch::TileInfo& tile,
                                                   const PointCrsPlan& crsPlan, bool hasConvertedInput) {
    fusion::lidar::LASHeaderInfo header = firstInput;

    // 1. every clip declares the run's coordinate system in the same words
    //  - files can state one system in different ways, and a virtual raster
    //    leaves out tiles whose system looks different from the first one's
    if (!crsPlan.outputCrs.IsEmpty()) {
        header.projectionWKT = crsPlan.outputCrs.WKT();
        header.geoKeyVLRs.clear();
        header.globalEncoding |= 0x0010; // bit 4: the coordinate system is WKT
    }

    // 2. converted coordinates need their own scale and offset
    //  - LAS stores coordinates as 32-bit whole numbers, so the offset sits
    //    at the tile and the steps are 1/1000 unit, or 1e-8 degree
    if (hasConvertedInput) {
        double finestStep = crsPlan.outputCrs.IsProjected() ? 0.001 : 1e-8;
        header.xScaleFactor = finestStep;
        header.yScaleFactor = finestStep;
        header.zScaleFactor = (std::min)(0.001, header.zScaleFactor > 0.0 ? header.zScaleFactor : 0.001);
        header.xOffset = std::floor(tile.bufferedMinX);
        header.yOffset = std::floor(tile.bufferedMinY);
        header.zOffset = 0.0;
    }
    return header;
}

// Buffered spatial clip of every overlapping LAS/LAZ file under inputPath
// (a directory of tiles, or a single point cloud file) into one per-tile
// point cloud (Stage 0). Every point-cloud-input stage in the pipeline
// reads from this file (or a later filterdata/thindata stage's output)
// rather than re-scanning the whole input itself. Points come from
// ForEachTilePoint, which reads an input file shared by several tiles once
// for all of them instead of once per tile, and converts them to the run's
// coordinate system. A tile whose own area holds no points has no data, even
// when its buffer reaches into a neighbor's points.
static ClipOutcome MaterializeTileClip(const std::filesystem::path& inputPath,
                                       const fusion::batch::TileInfo& tile,
                                       const PointCrsPlan& crsPlan,
                                       const std::unordered_set<std::string>& convertedFiles,
                                       const std::filesystem::path& outPath) {
    // 1. is any of the tile's input converted
    bool hasConvertedInput = false;
    for (const auto& source : tile.inputs) {
        if (convertedFiles.count(source.inputFile.u8string()) > 0) hasConvertedInput = true;
    }

    // 2. copy the points
    //  - a point on the right or bottom edge belongs to the next tile, as it
    //    does for raster cells
    fusion::lidar::LASWriter writer;
    size_t filesRead = 0;
    uint64_t pointsWritten = 0;
    uint64_t pointsInTile = 0;
    bool isWriterOk = true;
    bool isReadOk = fusion::batch::ForEachTilePoint(tile, inputPath,
        [&](const fusion::lidar::LASHeaderInfo& header) {
            if (++filesRead == 1) isWriterOk = writer.Open(outPath, MakeClipHeader(header, tile, crsPlan, hasConvertedInput));
        },
        [&](const fusion::lidar::PointRecord& pt) {
            if (!isWriterOk) return;
            isWriterOk = writer.WritePoint(pt);
            ++pointsWritten;
            if (pt.x >= tile.minX && pt.x < tile.maxX && pt.y > tile.minY && pt.y <= tile.maxY) ++pointsInTile;
        },
        crsPlan.reprojection);
    writer.Close();

    // 3. anything missing is a failure, never a smaller clip
    if (!isReadOk) return {StageStatus::Failed, "the input points could not be read"};
    if (filesRead < tile.inputs.size()) return {StageStatus::Failed, "an input file could not be opened"};
    if (!isWriterOk) return {StageStatus::Failed, "the tile's points could not be written; is the disk full?"};
    if (pointsInTile == 0) {
        std::error_code ec;
        std::filesystem::remove(outPath, ec);
        return {StageStatus::NoData, "no points in the tile"};
    }

    // 4. the finished clip holds every point written
    fusion::lidar::LASReader check;
    if (!check.Open(outPath) || check.GetPointCount() != pointsWritten) {
        return {StageStatus::Failed, "the tile's point file is incomplete; is the disk full?"};
    }
    return {StageStatus::Done, ""};
}

// Raster-input version of Stage 0: crops the input raster to the tile's
// buffered extent (limited to the area the raster covers) and writes it as
// the tile's buffered raster. Every raster-reading stage in the chain reads
// this file or a later stage's output.
static ClipOutcome MaterializeTileRasterClip(const std::filesystem::path& rasterPath,
                                             const fusion::raster::RasterInfo& rasterInfo,
                                             const fusion::batch::TileInfo& tile,
                                             const std::filesystem::path& outPath) {
    // 1. a tile outside the raster has nothing to crop
    bool isOutside = tile.minX >= rasterInfo.maxX || tile.maxX <= rasterInfo.minX ||
                     tile.minY >= rasterInfo.maxY || tile.maxY <= rasterInfo.minY;
    if (isOutside) return {StageStatus::NoData, "the input raster does not cover the tile"};

    // 2. limit the buffered extent to the area the raster covers
    double clipMinX = (std::max)(tile.bufferedMinX, rasterInfo.minX);
    double clipMaxX = (std::min)(tile.bufferedMaxX, rasterInfo.maxX);
    double clipMinY = (std::max)(tile.bufferedMinY, rasterInfo.minY);
    double clipMaxY = (std::min)(tile.bufferedMaxY, rasterInfo.maxY);

    // 3. crop
    if (!fusion::raster::GDALRaster::CropToExtent(rasterPath, outPath, clipMinX, clipMinY, clipMaxX, clipMaxY)) {
        return {StageStatus::Failed, "the input raster could not be cropped to the tile"};
    }
    return {StageStatus::Done, ""};
}

// Rewrites canopymaxima's tree-top CSV (TreeID,X,Y,Height,CrownDiameter) in
// place: drops rows whose (X,Y) falls in the tile's buffer zone, and
// prefixes TreeID with the tile name so IDs stay unique once every tile's
// table is concatenated.
static void FilterAndPrefixTreeTopTable(const std::filesystem::path& path, const fusion::batch::TileInfo& tile) {
    std::ifstream in(path);
    if (!in.is_open()) return;

    std::string header;
    std::getline(in, header);

    std::vector<std::string> keptLines;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::stringstream ss(line);
        std::string idStr, xStr, yStr, rest;
        std::getline(ss, idStr, ',');
        std::getline(ss, xStr, ',');
        std::getline(ss, yStr, ',');
        std::getline(ss, rest);

        double x = std::stod(xStr);
        double y = std::stod(yStr);
        if (x < tile.minX || x > tile.maxX || y < tile.minY || y > tile.maxY) continue;

        keptLines.push_back(tile.name + "_" + idStr + "," + xStr + "," + yStr + "," + rest);
    }
    in.close();

    std::ofstream out(path, std::ios::trunc);
    out << header << "\n";
    for (const auto& l : keptLines) out << l << "\n";
}

// Rewrites treeseg's crown-summary CSV (TreeID,MaxHeight,CrownArea_m2,
// PixelCount) in place: prefixes TreeID with the tile name. treeseg reports
// no X/Y per crown, so unlike canopymaxima's table this cannot be filtered
// to the tile's core extent -- rows for crowns centered in the buffer zone
// may appear in more than one tile's table. The crown-segment *raster* is
// still cropped to core extent, so the mosaicked raster has no overlap;
// only this table carries the limitation.
static void PrefixTreeIdColumn(const std::filesystem::path& path, const std::string& tileName) {
    std::ifstream in(path);
    if (!in.is_open()) return;

    std::string header;
    std::getline(in, header);

    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        size_t comma = line.find(',');
        if (comma == std::string::npos) continue;
        lines.push_back(tileName + "_" + line.substr(0, comma) + line.substr(comma));
    }
    in.close();

    std::ofstream out(path, std::ios::trunc);
    out << header << "\n";
    for (const auto& l : lines) out << l << "\n";
}

// treeseg's crown-summary table is written next to its (buffered) raster
// output with the same stem -- this derives that path the same way in both
// the per-tile run and finalization, so the two never disagree on the name.
static std::filesystem::path TreesegTablePath(const std::filesystem::path& subprocessOutputPath) {
    std::filesystem::path tablePath = subprocessOutputPath;
    tablePath.replace_extension(".csv");
    return tablePath;
}

// Returns false when the joined table cannot be written in full.
static bool ConcatenateCsvFiles(const std::vector<std::filesystem::path>& paths, const std::filesystem::path& outPath) {
    std::ofstream out(outPath, std::ios::trunc);
    bool wroteHeader = false;
    for (const auto& path : paths) {
        std::ifstream in(path);
        if (!in.is_open()) continue;
        std::string line;
        bool first = true;
        while (std::getline(in, line)) {
            if (first) {
                first = false;
                if (!wroteHeader) {
                    out << line << "\n";
                    wroteHeader = true;
                }
                continue;
            }
            if (!line.empty()) out << line << "\n";
        }
    }
    out.close();
    return !out.fail();
}

// The command line as UTF-8 text, whatever the system's code page.
static std::vector<std::string> CommandLineArguments() {
    std::vector<std::string> arguments;
    int count = 0;
    LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &count);
    for (int i = 0; wide && i < count; ++i) arguments.push_back(std::filesystem::path(wide[i]).u8string());
    if (wide) LocalFree(wide);
    return arguments;
}

// Reads exactly count comma-separated numbers; returns false for anything else.
static bool ParseNumbers(const std::string& text, size_t count, std::vector<double>& numbers) {
    numbers.clear();
    std::stringstream ss(text);
    std::string part;
    while (std::getline(ss, part, ',')) {
        char* end = nullptr;
        double number = std::strtod(part.c_str(), &end);
        if (part.empty() || *end != '\0' || !std::isfinite(number)) return false;
        numbers.push_back(number);
    }
    return numbers.size() == count;
}

// A coordinate system as one setting value: its name and codes, and a key of
// the full definition when the codes do not say everything.
static std::string DescribeCrs(const fusion::crs::CoordRef& crs) {
    if (crs.IsEmpty()) return "none declared";
    std::string text = crs.Name() + " (" + crs.Codes() + ")";
    if (crs.Codes().find("Unknown") != std::string::npos) text += " id " + fusion::batch::HashText(crs.WKT());
    return text;
}

// The recorded coordinate system when the chosen one is the same in
// practice. Files can describe one system in slightly different words, and
// without this a new file that sorts first could look like a changed setting.
static fusion::crs::CoordRef KeepRecordedCrs(const fusion::crs::CoordRef& chosen, const std::string& recordedWkt) {
    if (chosen.IsEmpty() || recordedWkt.empty()) return chosen;
    std::string problem;
    fusion::crs::CoordRef recorded = fusion::crs::CoordRef::FromText(recordedWkt, problem);
    bool isSame = !recorded.IsEmpty() && recorded.Name() == chosen.Name() && recorded.Codes() == chosen.Codes() &&
                  recorded.IsConsistentHoriz(chosen) && recorded.IsConsistentZUnits(chosen);
    return isSame ? recorded : chosen;
}

// Opens every input point file once in parallel to learn whether it can be
// read, its point count, its COPC flag, and its coordinate system, chooses the
// run's coordinate system by the rules gridmetrics uses, and then finds each
// file's extent in it. Populates scannedFiles in sorted order so callers can
// reuse those headers in ResolveProjectExtent and BatchPipeline without
// re-opening every file. Returns false, with error set, when the inputs cannot
// be brought together.
static bool SurveyPointFiles(const std::filesystem::path& inputPath, const fusion::cli::CrsOptions& crsOptions,
                             const std::string& recordedWkt, int numThreads,
                             std::vector<InputFileFacts>& files,
                             std::vector<fusion::batch::InputFileInfo>& scannedFiles,
                             PointCrsPlan& crsPlan, std::string& error) {
    // 1. open every file in parallel
    std::vector<std::filesystem::path> paths = fusion::lidar::ResolveInputFiles({inputPath.string()});
    files.resize(paths.size());
    std::vector<fusion::crs::CoordRef> declaredPerFile(paths.size());
    std::vector<char> isCopcPerFile(paths.size(), 0);
    std::vector<uint8_t> pointFormatPerFile(paths.size(), 0);

    int workerCount = (std::max)(1, (std::min)((std::max)(1, numThreads), static_cast<int>(paths.size())));
    std::atomic<size_t> nextIndex{0};
    auto openWorker = [&]() {
        while (true) {
            size_t i = nextIndex.fetch_add(1);
            if (i >= paths.size()) break;
            InputFileFacts facts = fusion::batch::DescribeInputFile(paths[i]);
            fusion::lidar::LASReader reader;
            if (reader.Open(paths[i])) {
                const auto& header = reader.GetHeader();
                facts.isReadable = true;
                facts.pointCount = header.pointCount;
                facts.minX = header.minX;
                facts.minY = header.minY;
                facts.maxX = header.maxX;
                facts.maxY = header.maxY;
                isCopcPerFile[i] = reader.IsCOPC() ? 1 : 0;
                pointFormatPerFile[i] = header.pointFormat;
                std::string problem;
                declaredPerFile[i] = fusion::crs::CrsFromLasHeader(header, problem);
                reader.Close();
            } else {
                facts.message = "could not be opened as a LAS or LAZ file";
            }
            files[i] = std::move(facts);
        }
    };
    if (workerCount == 1) {
        openWorker();
    } else {
        std::vector<std::thread> workers;
        workers.reserve(static_cast<size_t>(workerCount));
        for (int w = 0; w < workerCount; ++w) workers.emplace_back(openWorker);
        for (auto& worker : workers) worker.join();
    }

    std::vector<fusion::crs::CoordRef> declaredCrs;
    for (size_t i = 0; i < files.size(); ++i) {
        if (files[i].isReadable) {
            declaredCrs.push_back(declaredPerFile[i]);
        } else {
            std::cerr << "Warning: " << files[i].path.u8string() << " " << files[i].message
                      << "; its points are missing from the results.\n";
        }
    }

    // 2. choose the coordinate system
    auto survey = crsOptions.SurveyInputCrs(declaredCrs);
    if (!survey.error.empty()) {
        error = survey.error;
        return false;
    }
    if (!survey.summary.empty()) std::cerr << "Warning: " << survey.summary << "\n";
    crsPlan.outputCrs = KeepRecordedCrs(survey.targetCrs, recordedWkt);
    bool needsReprojection = crsOptions.HasOutCrs() || survey.isConversionNeeded;
    if (needsReprojection) {
        crsPlan.reprojection = crsOptions.ToReprojection(crsPlan.outputCrs);
        std::cout << "[Pipeline] Output coordinate system: " << crsPlan.outputCrs.Name() << " (" << crsPlan.outputCrs.Codes()
                  << "); points are converted to it as they are read.\n";

        // 3. the extents in that system, read in parallel
        std::vector<std::string> reprojErrors(files.size());
        std::atomic<size_t> nextReproj{0};
        auto reprojWorker = [&]() {
            while (true) {
                size_t i = nextReproj.fetch_add(1);
                if (i >= files.size()) break;
                InputFileFacts& facts = files[i];
                if (!facts.isReadable) continue;
                fusion::lidar::LASReader reader;
                std::string message;
                if (!fusion::batch::OpenInputFile(reader, facts.path, crsPlan.reprojection, message)) {
                    reprojErrors[i] = facts.path.u8string() + ": " + message;
                    continue;
                }
                const auto& header = reader.GetHeader();
                facts.isConverted = header.isReprojected;
                facts.minX = header.minX;
                facts.minY = header.minY;
                facts.maxX = header.maxX;
                facts.maxY = header.maxY;
                reader.Close();
            }
        };
        if (workerCount == 1) {
            reprojWorker();
        } else {
            std::vector<std::thread> workers;
            workers.reserve(static_cast<size_t>(workerCount));
            for (int w = 0; w < workerCount; ++w) workers.emplace_back(reprojWorker);
            for (auto& worker : workers) worker.join();
        }
        for (const auto& err : reprojErrors) {
            if (!err.empty()) {
                error = err;
                return false;
            }
        }
    }

    // 4. build reusable InputFileInfo records in sorted order
    scannedFiles.clear();
    scannedFiles.reserve(files.size());
    for (size_t i = 0; i < files.size(); ++i) {
        if (!files[i].isReadable) continue;
        fusion::batch::InputFileInfo info;
        info.path = files[i].path;
        info.minX = files[i].minX;
        info.maxX = files[i].maxX;
        info.minY = files[i].minY;
        info.maxY = files[i].maxY;
        info.isCOPC = isCopcPerFile[i] != 0;
        info.pointFormat = pointFormatPerFile[i];
        scannedFiles.push_back(std::move(info));
    }
    return true;
}

// The raster version of SurveyPointFiles. pipeline does not convert rasters,
// so rasters in different systems, or an /outcrs that differs from theirs,
// stop the run.
static bool SurveyRasterFiles(const std::filesystem::path& inputPath, const fusion::cli::CrsOptions& crsOptions,
                              std::vector<InputFileFacts>& files, PointCrsPlan& crsPlan, std::string& error) {
    // 1. open every raster
    std::vector<std::filesystem::path> paths = {inputPath};
    if (std::filesystem::is_directory(inputPath)) paths = fusion::raster::GDALRaster::ListRasterFiles(inputPath);
    std::vector<fusion::crs::CoordRef> declaredCrs;
    for (const auto& path : paths) {
        InputFileFacts facts = fusion::batch::DescribeInputFile(path);
        fusion::raster::GDALRaster raster;
        if (raster.Open(path)) {
            const auto& info = raster.GetInfo();
            facts.isReadable = true;
            facts.minX = info.minX;
            facts.minY = info.minY;
            facts.maxX = info.maxX;
            facts.maxY = info.maxY;
            std::string problem;
            declaredCrs.push_back(info.projectionWKT.empty() ? fusion::crs::CoordRef()
                                                             : fusion::crs::CoordRef::FromText(info.projectionWKT, problem));
        } else {
            facts.message = "could not be opened as a raster";
            std::cerr << "Warning: " << facts.path.u8string() << " " << facts.message << ".\n";
        }
        files.push_back(facts);
    }

    // 2. they must already be in one system
    auto survey = crsOptions.SurveyInputCrs(declaredCrs);
    if (survey.isConversionNeeded) {
        error = "pipeline does not convert raster input between coordinate systems. " + survey.summary +
                " Convert the rasters first, or run gridmetrics, which converts them as it reads.";
        return false;
    }
    crsPlan.outputCrs = survey.targetCrs;
    return true;
}

// Says what differs from the recorded run, and what to do about it.
static std::string ExplainDifferentSettings(const fusion::batch::PlanComparison& comparison,
                                            const std::filesystem::path& processingDir, bool hasExtent, bool isSubsetRebuild) {
    std::ostringstream text;
    text << "The results recorded in " << processingDir.u8string()
         << " were made with other settings, so nothing was processed.\n";
    for (const auto& change : comparison.changes) {
        text << "  " << change.name << ": was " << (change.oldValue.empty() ? "not set" : change.oldValue)
             << ", now " << (change.newValue.empty() ? "not set" : change.newValue) << "\n";
    }
    if (comparison.changes.empty()) text << "  (run_info.json does not say what the earlier settings were)\n";
    text << "  Stages affected:";
    for (const auto& stage : comparison.stages) text << " " << stage;
    text << "\n";

    // the extent follows the input files unless it is given
    for (const auto& change : comparison.changes) {
        if (change.name != "extent" || hasExtent || change.oldValue.empty() || change.newValue.empty()) continue;
        text << "No /extent was given, so the area comes from the input files and the tiles start at its corner. "
                "New or changed files moved that corner or the far edge, and every tile with it.\n"
                "To keep the finished tiles, give the earlier area: /extent:" << change.oldValue << "\n"
                "For a project that will grow, start a new output folder with fixed tiles (/tileorigin:0,0), whose "
                "names and edges do not depend on the area.\n";
    }
    if (isSubsetRebuild) {
        text << "/rebuild with /tiles or /retryfailed redoes only those tiles, and the others would keep the earlier settings. "
                "Use /rebuild alone to redo every tile, or give another /output folder.";
    } else {
        text << "Use /rebuild to redo every tile with the new settings, or give another /output folder.";
    }
    return text.str();
}

// How a stage's tool is started: the program file, and the arguments that
// come before the tool's own.
struct ToolCommand {
    std::filesystem::path program;
    std::vector<std::string> leadingArguments;
};

// The only place that knows where the tools are. Each tool is its own
// program in toolsDir, so there are no leading arguments.
static ToolCommand FindToolCommand(const std::filesystem::path& toolsDir, const StageSpec& stage) {
    return {toolsDir / stage.exeName, {}};
}

// What a tile still needs.
struct TileNeeds {
    bool needsClip{false};
    std::vector<bool> needsStage; // one per planned stage
};

static int RunPipeline(int argc, char* argv[]) {
    fusion::cli::ArgumentParser parser("pipeline", "Multi-tool batch pipeline: tiles/buffers the input once and chains any of the FUSION2 tools per tile");
    parser.AddOption("pipeline", "Comma-separated ordered list of stages to chain per tile, e.g. groundfilter,canopymodel,canopymaxima");
    parser.AddOption("tool", "Shorthand for a single-stage /pipeline:<name>");
    parser.AddOption("input", "Input directory of LAS/LAZ files, or a single LAS/LAZ file");
    parser.AddOption("output", "Output directory for finalized rasters/tables");
    parser.AddOption("extent", "Project extent LLX,LLY,URX,URY, in the output coordinate system (default: the extent of the input files, snapped to the cell size)");
    parser.AddOption("tilesize", "Tile width,height in project units", "1000,1000");
    parser.AddOption("tileorigin", "Use fixed tiles: full tiles of a grid that starts at X,Y, named by column and row, so tile names and edges do not change when the project area does. Needs /cellsize, with the tile size a whole multiple of it");
    parser.AddOption("buffer", "Tile buffer distance", "50");
    parser.AddOption("threads", "Number of parallel worker threads (parallel child processes)", "4");
    parser.AddOption("processingdir", "Interim-product/state subfolder (default: <output>/_processing)");
    parser.AddFlag("plan", "Write the tile list and run description to the processing folder, say what is left to do, and exit without processing");
    parser.AddFlag("rebuild", "Ignore recorded state and redo every tile/stage");
    parser.AddOption("tiles", "Comma-separated tile names to process (default: all)");
    parser.AddFlag("retryfailed", "Process only tiles with a recorded failed stage");
    parser.AddOption("toolsdir", "Directory containing the sibling tool .exe files (default: this executable's own directory)");
    parser.AddFlag("cleanup", "Delete the processing subfolder after a fully successful run. Raster stages also need /merge, because their .vrt files read the tiles in that folder");
    parser.AddFlag("merge", "Also merge each raster stage's VRT into a single global GeoTIFF");
    fusion::cli::CrsOptions::RegisterOptions(parser);
    fusion::cli::InputCheckOptions::RegisterOptions(parser);

    // Options forwarded verbatim into whichever stage understands them.
    for (const auto& name : kForwardableOptions) {
        if (name != "dtmcrs" && name != "threads") parser.AddOption(name, "Forwarded to whichever stage(s) accept it");
    }
    for (const auto& name : kForwardableFlags) {
        if (name != "noautoz") parser.AddFlag(name, "Forwarded to whichever stage(s) accept it");
    }

    if (!parser.Parse(argc, argv)) {
        return kExitOk;
    }
    fusion::cli::InputCheckOptions::Apply(parser);

    auto optInput = parser.GetOption("input");
    auto optOutput = parser.GetOption("output");
    if (!optInput || !optOutput) {
        std::cerr << "Error: /input and /output directory parameters are required.\n";
        parser.PrintHelp();
        return kExitCouldNotRun;
    }
    // absolute, so the recorded paths mean the same to every program
    std::filesystem::path inputPath = std::filesystem::absolute(*optInput).lexically_normal();
    std::filesystem::path outputDir = std::filesystem::absolute(*optOutput).lexically_normal();
    if (!std::filesystem::exists(inputPath)) {
        std::cerr << "Error: /input does not exist: " << inputPath.u8string() << "\n";
        return kExitCouldNotRun;
    }

    // 1. Resolve and validate the requested stage chain.
    std::vector<std::string> stageNames;
    if (auto p = parser.GetOption("pipeline")) {
        stageNames = SplitCommaList(*p);
    } else if (auto t = parser.GetOption("tool")) {
        stageNames = {*t};
    } else {
        std::cerr << "Error: /pipeline:<stage1,stage2,...> or /tool:<name> is required.\n";
        return kExitCouldNotRun;
    }

    // 1b. a raster file, or a folder holding only rasters, starts the run from
    //     a raster instead of a point cloud
    bool isRasterInput = fusion::batch::DirectoryHoldsOnlyRasters(inputPath) ||
                         (std::filesystem::is_regular_file(inputPath) &&
                          fusion::batch::IsRasterFileExtension(inputPath.extension().string()));

    std::string validationError;
    if (!fusion::batch::ValidateStageChain(stageNames, validationError, isRasterInput)) {
        std::cerr << "Error: " << validationError << "\n";
        return kExitCouldNotRun;
    }

    // 2. Resolve run-level paths and options.
    std::filesystem::path processingDir = std::filesystem::absolute(
        parser.GetOption("processingdir").value_or((outputDir / "_processing").string())).lexically_normal();
    std::filesystem::path toolsDir = parser.GetOption("toolsdir") ? std::filesystem::path(*parser.GetOption("toolsdir")) : fusion::batch::GetExecutableDir();
    bool isPlanOnly = parser.HasFlag("plan");
    bool isRebuild = parser.HasFlag("rebuild");
    bool cleanupAfter = parser.HasFlag("cleanup");
    bool alsoMerge = parser.HasFlag("merge");
    bool isRetryFailed = parser.HasFlag("retryfailed");
    std::unordered_set<std::string> tileFilter;
    if (auto t = parser.GetOption("tiles")) {
        for (const auto& name : SplitCommaList(*t)) tileFilter.insert(name);
    }
    int numThreads = std::stoi(parser.GetOption("threads").value_or("4"));

    for (const auto& stageName : stageNames) {
        std::filesystem::path exePath = FindToolCommand(toolsDir, *fusion::batch::FindStage(stageName)).program;
        if (std::filesystem::exists(exePath)) continue;
        std::cerr << "Error: " << exePath.u8string() << " was not found; give the folder of the FUSION2 tools with /toolsdir.\n";
        return kExitCouldNotRun;
    }

    fusion::cli::CrsOptions crsOptions;
    std::string error;
    if (!fusion::cli::CrsOptions::FromParser(parser, crsOptions, error)) {
        std::cerr << "Error: " << error << "\n";
        return kExitCouldNotRun;
    }

    // 2b. the tile grid options
    fusion::batch::TileGridSpec gridSpec;
    std::vector<double> numbers;
    bool hasExtent = false;
    if (auto ext = parser.GetOption("extent")) {
        if (!ParseNumbers(*ext, 4, numbers) || numbers[0] >= numbers[2] || numbers[1] >= numbers[3]) {
            std::cerr << "Error: /extent needs four numbers, LLX,LLY,URX,URY, with the lower left corner first.\n";
            return kExitCouldNotRun;
        }
        gridSpec.minX = numbers[0];
        gridSpec.minY = numbers[1];
        gridSpec.maxX = numbers[2];
        gridSpec.maxY = numbers[3];
        hasExtent = true;
    }
    if (!ParseNumbers(parser.GetOption("tilesize").value_or("1000,1000"), 2, numbers) || numbers[0] <= 0.0 || numbers[1] <= 0.0) {
        std::cerr << "Error: /tilesize needs two numbers above zero, width,height.\n";
        return kExitCouldNotRun;
    }
    gridSpec.tileSizeX = numbers[0];
    gridSpec.tileSizeY = numbers[1];
    if (!ParseNumbers(parser.GetOption("buffer").value_or("50"), 1, numbers) || numbers[0] < 0.0) {
        std::cerr << "Error: /buffer needs a number that is zero or more.\n";
        return kExitCouldNotRun;
    }
    gridSpec.bufferDistance = numbers[0];
    double extentSnap = 1.0;
    if (auto cellSize = parser.GetOption("cellsize")) {
        if (!ParseNumbers(*cellSize, 1, numbers) || numbers[0] <= 0.0) {
            std::cerr << "Error: /cellsize needs a number above zero.\n";
            return kExitCouldNotRun;
        }
        extentSnap = numbers[0];
    }
    if (auto origin = parser.GetOption("tileorigin")) {
        if (!ParseNumbers(*origin, 2, numbers)) {
            std::cerr << "Error: /tileorigin needs two numbers, X,Y.\n";
            return kExitCouldNotRun;
        }
        gridSpec.hasFixedTiles = true;
        gridSpec.originX = numbers[0];
        gridSpec.originY = numbers[1];

        // tiles hold whole cells only when their size is a multiple of the cell size
        if (!isRasterInput && !parser.WasExplicit("cellsize")) {
            std::cerr << "Error: /tileorigin needs /cellsize, so that each tile can be checked to hold whole cells.\n";
            return kExitCouldNotRun;
        }
        for (double tileSize : {gridSpec.tileSizeX, gridSpec.tileSizeY}) {
            double cells = tileSize / extentSnap;
            if (std::round(cells) >= 1.0 && std::fabs(cells - std::round(cells)) <= 1e-6) continue;
            std::cerr << "Error: with /tileorigin the tile size must be a whole multiple of the cell size, and "
                      << tileSize << " is not a multiple of " << extentSnap << ".\n";
            return kExitCouldNotRun;
        }
    }

    // 2c. the ground raster must exist before hours are spent on tiles
    auto forwardedOptions = BuildForwardedOptions(parser);
    std::string groundDescription;
    if (auto ground = forwardedOptions.find("ground"); ground != forwardedOptions.end()) {
        ground->second = std::filesystem::absolute(ground->second).lexically_normal().string();
        if (!std::filesystem::exists(ground->second)) {
            std::cerr << "Error: the /ground raster does not exist: " << ground->second << "\n";
            return kExitCouldNotRun;
        }
        groundDescription = fusion::batch::DescribeGround(ground->second);
    }

    // 3. Take the processing folder and read what earlier runs recorded.
    //  - a folder that cannot be read is left exactly as it is, so this is
    //    checked before anything is written there
    const std::filesystem::path runInfoPath = processingDir / "run_info.json";
    const std::filesystem::path statePath = processingDir / "pipeline_state.csv";
    const std::filesystem::path stopRequestPath = processingDir / "stop.request";
    fusion::batch::RunInfo recordedRun;
    fusion::batch::PipelineState state;
    fusion::batch::InputFileLog inputFileLog;
    const std::filesystem::path inputFilesPath = processingDir / "input_files.csv";
    auto findUnreadableFile = [&]() -> std::filesystem::path {
        if (std::filesystem::exists(runInfoPath) && !fusion::batch::ReadRunInfo(runInfoPath, recordedRun)) return runInfoPath;
        if (!state.Load(statePath)) return statePath;
        if (!inputFileLog.Load(inputFilesPath)) return inputFilesPath;
        return {};
    };
    if (auto unreadable = findUnreadableFile(); !unreadable.empty()) {
        std::cerr << "Error: " << unreadable.u8string() << " is not in the format this version of pipeline reads. "
                     "Nothing was changed. Give another /output folder, or move the old one aside yourself.\n";
        return kExitCouldNotRun;
    }
    std::filesystem::create_directories(outputDir);
    std::filesystem::create_directories(processingDir);
    fusion::batch::FolderLock folderLock;
    if (!folderLock.Acquire(processingDir)) {
        std::cerr << "Error: another pipeline run is using " << processingDir.u8string() << ".\n";
        return kExitCouldNotRun;
    }
    //  - read again, now that no other run can be writing
    bool hasRecordedRun = std::filesystem::exists(runInfoPath);
    if (!findUnreadableFile().empty()) {
        std::cerr << "Error: the run folder changed while it was being read: " << processingDir.u8string() << "\n";
        return kExitCouldNotRun;
    }

    if (isRetryFailed) {
        for (const auto& name : state.TilesWithStatus(StageStatus::Failed)) tileFilter.insert(name);
        if (tileFilter.empty()) {
            std::cout << "[Pipeline] /retryfailed: no failed tiles recorded in " << statePath.u8string() << ". Nothing to do.\n";
            return kExitOk;
        }
    }
    bool isFullRebuild = isRebuild && tileFilter.empty();

    // 4. Look at every input file and settle the coordinate system.
    std::vector<InputFileFacts> inputFiles;
    std::vector<fusion::batch::InputFileInfo> scannedInputFiles;
    PointCrsPlan crsPlan;
    bool isSurveyOk = isRasterInput
        ? SurveyRasterFiles(inputPath, crsOptions, inputFiles, crsPlan, error)
        : SurveyPointFiles(inputPath, crsOptions, isFullRebuild ? std::string() : recordedRun.crsWkt,
                           numThreads, inputFiles, scannedInputFiles, crsPlan, error);
    if (!isSurveyOk) {
        std::cerr << "Error: " << error << "\n";
        return kExitCouldNotRun;
    }
    std::unordered_set<std::string> convertedFiles;
    for (const auto& file : inputFiles) {
        if (file.isConverted) convertedFiles.insert(file.path.u8string());
    }

    // 5. Build the tile grid and hand tile dispatch to BatchPipeline, exactly
    //    as gridmetrics's own batch mode does -- just with generateVRT off,
    //    since finalization here is per-stage, not one mosaic.
    //  - without /extent, the extent of the input files is used, snapped to
    //    /cellsize (or to whole units when no /cellsize is forwarded)
    std::string extentMessage;

    // A folder of rasters is mosaicked into one VRT file in the processing
    // folder, and the project extent comes from the raster.
    std::filesystem::path rasterInputPath;
    fusion::raster::RasterInfo rasterInputInfo;
    if (isRasterInput) {
        rasterInputPath = inputPath;
        if (std::filesystem::is_directory(inputPath)) {
            rasterInputPath = processingDir / "input_raster_mosaic.vrt";
            if (!fusion::raster::GDALRaster::BuildVRTFromDirectory(inputPath, rasterInputPath)) {
                std::cerr << "Error: could not mosaic the raster files in " << inputPath.string() << ".\n";
                return kExitCouldNotRun;
            }
        }
        fusion::raster::GDALRaster rasterProbe;
        if (!rasterProbe.Open(rasterInputPath)) {
            std::cerr << "Error: could not open input raster '" << rasterInputPath.string() << "'.\n";
            return kExitCouldNotRun;
        }
        rasterInputInfo = rasterProbe.GetInfo();
        rasterProbe.Close();
        if (!fusion::batch::ResolveRasterProjectExtent(rasterInputInfo, hasExtent, extentSnap, gridSpec, extentMessage)) {
            std::cerr << "Error: " << extentMessage << "\n";
            return kExitCouldNotRun;
        }
    } else if (!fusion::batch::ResolveProjectExtent(scannedInputFiles, inputPath, hasExtent, extentSnap, gridSpec, extentMessage)) {
        std::cerr << "Error: " << extentMessage << "\n";
        return kExitCouldNotRun;
    }
    if (!extentMessage.empty()) std::cout << "[Pipeline] " << extentMessage << "\n";
    if (gridSpec.hasFixedTiles) fusion::batch::TileGridManager::SnapToFixedTiles(gridSpec);

    fusion::batch::PipelineJobOptions jobOpts;
    // a raster input holds no point files to split, so scannedInputFiles is empty
    jobOpts.inputPointCloudDir = isRasterInput ? rasterInputPath : inputPath;
    jobOpts.reprojection = crsPlan.reprojection;
    jobOpts.outputDir = outputDir;
    jobOpts.numThreads = numThreads;
    jobOpts.generateVRT = false;
    jobOpts.splitDir = processingDir / "_tile_points";
    jobOpts.hasInputFiles = true;
    jobOpts.inputFiles = scannedInputFiles;
    fusion::batch::BatchPipeline batch(gridSpec, jobOpts);
    const std::vector<fusion::batch::TileInfo> tiles = batch.GetTiles();
    std::vector<std::string> inputKeys = fusion::batch::BuildInputKeys(tiles, gridSpec, inputFiles);

    // 5b. a name in /tiles that is not in the grid is a mistake, not an empty job
    if (!tileFilter.empty() && !isRetryFailed) {
        std::unordered_set<std::string> unknownNames = tileFilter;
        for (const auto& tile : tiles) unknownNames.erase(tile.name);
        if (!unknownNames.empty()) {
            std::cerr << "Error: /tiles names a tile that is not in this run: " << *unknownNames.begin() << "\n";
            return kExitCouldNotRun;
        }
    }

    // 6. Work out which settings affect each stage.
    auto joinNumbers = [](const std::vector<double>& values) {
        std::string text;
        for (double value : values) text += (text.empty() ? "" : ",") + fusion::batch::FormatNumber(value);
        return text;
    };
    fusion::batch::SettingsMap clipSettings;
    clipSettings["input_type"] = isRasterInput ? "raster" : "points";
    clipSettings["tilesize"] = joinNumbers({gridSpec.tileSizeX, gridSpec.tileSizeY});
    clipSettings["buffer"] = joinNumbers({gridSpec.bufferDistance});
    if (gridSpec.hasFixedTiles) clipSettings["tileorigin"] = joinNumbers({gridSpec.originX, gridSpec.originY});
    else clipSettings["extent"] = joinNumbers({gridSpec.minX, gridSpec.minY, gridSpec.maxX, gridSpec.maxY});
    clipSettings["output_crs"] = DescribeCrs(crsPlan.outputCrs);
    if (!crsOptions.inCrs.IsEmpty()) clipSettings["incrs"] = DescribeCrs(crsOptions.inCrs);
    if (!crsOptions.convertHeights) clipSettings["noautoz"] = "true";
    // Anchor all point-to-raster stages on one shared grid lattice so
    // neighboring tiles share exact cell edges after cropping.
    if (!isRasterInput) {
        double gridOriginX = gridSpec.hasFixedTiles ? gridSpec.originX : gridSpec.minX;
        double gridOriginY = gridSpec.hasFixedTiles ? gridSpec.originY : gridSpec.maxY;
        forwardedOptions["gridorigin"] = joinNumbers({gridOriginX, gridOriginY});

        // A cell that reaches past its tile further than the buffer does would
        // be missing points, and would replace the neighbor's complete cell
        for (const auto& stageName : stageNames) {
            const auto* stage = fusion::batch::FindStage(stageName);
            if (!stage || stage->defaultCellSize <= 0.0) continue;
            double cellSize = parser.WasExplicit("cellsize") ? extentSnap : stage->defaultCellSize;
            double overhang = fusion::batch::LargestCellOverhang(tiles, gridOriginX, gridOriginY, cellSize);
            if (overhang <= gridSpec.bufferDistance + 1e-6 * cellSize) continue;
            std::cerr << "Error: " << stageName << " cells of " << cellSize << " reach up to " << overhang
                      << " past the tile edges, but each tile reads points only " << gridSpec.bufferDistance
                      << " past its edges (/buffer), so those cells would be missing points. Use a /tilesize and /extent "
                         "that are whole multiples of the cell size, or a /buffer of at least " << std::ceil(overhang) << ".\n";
            return kExitCouldNotRun;
        }
    }
    fusion::batch::RunPlan plan = fusion::batch::PlanStages(stageNames, forwardedOptions, clipSettings, groundDescription);

    // 6b. a ground raster in another coordinate system than the points
    //  - gridmetrics converts while it reads; the other tools do not
    std::vector<std::string> plainGroundStages;
    bool isGroundUsed = false;
    for (const auto& stage : plan.stages) {
        if (!stage.usesGroundOption) continue;
        isGroundUsed = true;
        if (stage.name != "gridmetrics") plainGroundStages.push_back(stage.name);
    }
    if (isGroundUsed) {
        fusion::raster::GDALRaster groundProbe;
        if (!groundProbe.Open(forwardedOptions["ground"])) {
            std::cerr << "Error: could not open the /ground raster " << forwardedOptions["ground"] << ".\n";
            return kExitCouldNotRun;
        }
        auto conversion = crsOptions.PrepareGroundConversion(crsPlan.outputCrs, groundProbe.GetInfo().projectionWKT);
        groundProbe.Close();
        if (!conversion.error.empty()) {
            std::cerr << "Error: " << conversion.error << "\n";
            return kExitCouldNotRun;
        }
        // heights the user converts with /zmult_ground are in the points' unit already
        bool isOnlyUnitDifferent = conversion.IsActive() && !conversion.pointsToGround->NeedsHorizontal();
        bool isUnitHandled = isOnlyUnitDifferent && parser.WasExplicit("zmult_ground");
        if (conversion.IsActive() && !plainGroundStages.empty() && !isUnitHandled) {
            std::cerr << "Error: the /ground raster is in " << conversion.groundCrs.Name() << " (" << conversion.groundCrs.Codes()
                      << ", heights in " << conversion.groundCrs.ZUnit().name << ") and the points are read in " << crsPlan.outputCrs.Name()
                      << " (" << crsPlan.outputCrs.Codes() << ", heights in " << crsPlan.outputCrs.ZUnit().name << "). "
                      << plainGroundStages.front() << " does not convert between them; only gridmetrics does. "
                      << (isOnlyUnitDifferent ? "Give /zmult_ground to convert the raster's heights, or convert the raster first. "
                                              : "Convert the raster first, or use /outcrs to read the points in the raster's system. ")
                      << "If the raster declares the wrong system, give the right one with /dtmcrs.\n";
            return kExitCouldNotRun;
        }
        if (!conversion.warning.empty()) std::cerr << "Warning: " << conversion.warning << "\n";
    }

    // 7. Stop when finished results came from other settings.
    auto isSelected = [&](const std::string& tileName) -> bool {
        return tileFilter.empty() || tileFilter.count(tileName) > 0;
    };
    auto comparison = fusion::batch::ComparePlan(plan, state, recordedRun.stageSettings,
        [&](const std::string& tileName) { return isRebuild && isSelected(tileName); });
    if (comparison.isDifferent) {
        std::cerr << "Error: " << ExplainDifferentSettings(comparison, processingDir, hasExtent, isRebuild) << "\n";
        return kExitCouldNotRun;
    }
    if (hasRecordedRun && !isFullRebuild && recordedRun.engineVersion != fusion::batch::EngineVersion()) {
        std::cerr << "Warning: earlier tiles were made by FUSION2 " << recordedRun.engineVersion << " and this is "
                  << fusion::batch::EngineVersion() << "; use /rebuild if the results must come from one version.\n";
    }

    // 8. Find what each tile still needs.
    //  - the files of one tile; a raster stage's buffered raster is what
    //    later stages read, and its trimmed raster is the result
    auto tileDirOf = [&](const fusion::batch::TileInfo& tile) { return processingDir / tile.name; };
    auto clipPathOf = [&](const fusion::batch::TileInfo& tile) {
        return tileDirOf(tile) / (isRasterInput ? "clip.tif" : "clip.laz");
    };
    auto resultPathOf = [&](const fusion::batch::TileInfo& tile, const PlannedStage& stage) {
        return tileDirOf(tile) / (stage.name + stage.spec->outputExt);
    };
    auto toolOutputPathOf = [&](const fusion::batch::TileInfo& tile, const PlannedStage& stage) {
        return stage.spec->outputKind == ArtifactKind::Raster
            ? tileDirOf(tile) / (stage.name + "_buffered" + stage.spec->outputExt)
            : resultPathOf(tile, stage);
    };
    std::function<std::filesystem::path(const fusion::batch::TileInfo&, const std::string&)> passedOnPathOf =
        [&](const fusion::batch::TileInfo& tile, const std::string& stageName) -> std::filesystem::path {
            if (stageName == kClipStage) return clipPathOf(tile);
            const PlannedStage& stage = *plan.Find(stageName);
            return stage.spec->resolveOutputPath(passedOnPathOf(tile, stage.source), toolOutputPathOf(tile, stage));
        };

    //  - a result counts when it is done, came from these settings and these
    //    input files, and its file is still there
    auto inputKeyOf = [&](const fusion::batch::TileInfo& tile) -> const std::string& { return inputKeys[tile.tileID - 1]; };
    auto hasResult = [&](const fusion::batch::TileInfo& tile, const std::string& stageName,
                         StageStatus status, const std::filesystem::path& path) -> bool {
        auto result = state.Find(tile.name, stageName);
        return result && result->status == status && result->settingsKey == plan.KeyOf(stageName) &&
               result->inputKey == inputKeyOf(tile) && (path.empty() || std::filesystem::exists(path));
    };
    auto isKnownEmpty = [&](const fusion::batch::TileInfo& tile) {
        return !isRebuild && hasResult(tile, kClipStage, StageStatus::NoData, {});
    };
    auto findNeeds = [&](const fusion::batch::TileInfo& tile) -> TileNeeds {
        TileNeeds needs;
        needs.needsStage.assign(plan.stages.size(), true);
        needs.needsClip = isRebuild || !hasResult(tile, kClipStage, StageStatus::Done, clipPathOf(tile));
        if (isRebuild) return needs;
        for (size_t stage_i = 0; stage_i < plan.stages.size(); ++stage_i) {
            const PlannedStage& stage = plan.stages[stage_i];
            needs.needsStage[stage_i] = !hasResult(tile, stage.name, StageStatus::Done, resultPathOf(tile, stage));
        }
        // a stage that will run needs the files it reads, so a finished stage
        // whose passed-on file is gone runs again
        for (size_t stage_i = plan.stages.size(); stage_i-- > 0;) {
            if (!needs.needsStage[stage_i]) continue;
            for (const std::string& readStage : {plan.stages[stage_i].source, plan.stages[stage_i].groundSource}) {
                if (readStage.empty() || readStage == kClipStage) continue;
                if (std::filesystem::exists(passedOnPathOf(tile, readStage))) continue;
                for (size_t earlier_j = 0; earlier_j < stage_i; ++earlier_j) {
                    if (plan.stages[earlier_j].name == readStage) needs.needsStage[earlier_j] = true;
                }
            }
        }
        return needs;
    };
    auto isFinishedTile = [&](const fusion::batch::TileInfo& tile) -> bool {
        if (isKnownEmpty(tile)) return true;
        TileNeeds needs = findNeeds(tile);
        return !needs.needsClip && std::find(needs.needsStage.begin(), needs.needsStage.end(), true) == needs.needsStage.end();
    };

    // 9. Describe the run in the processing folder.
    fusion::batch::RunInfo runInfo;
    runInfo.state = isPlanOnly ? "planned" : "running";
    runInfo.startedAt = fusion::batch::CurrentTimestamp();
    runInfo.command = CommandLineArguments();
    runInfo.stages = {kClipStage};
    runInfo.stages.insert(runInfo.stages.end(), stageNames.begin(), stageNames.end());
    runInfo.grid = gridSpec;
    runInfo.crsWkt = crsPlan.outputCrs.WKT();
    // the settings behind every recorded key are carried over, so a later run
    // can still name them
    if (!isFullRebuild || isPlanOnly) runInfo.stageSettings = recordedRun.stageSettings;
    runInfo.stageSettings[plan.clipKey] = {kClipStage, plan.clipSettings};
    runInfo.settings = plan.clipSettings;
    for (const auto& stage : plan.stages) {
        runInfo.stageSettings[stage.settingsKey] = {stage.name, stage.settings};
        for (const auto& [name, value] : stage.settings) {
            bool isChainLink = name.rfind("input of ", 0) == 0 || name.rfind("ground of ", 0) == 0;
            if (!isChainLink) runInfo.settings[name] = value;
        }
    }

    if (!fusion::batch::WriteTilesCsv(processingDir / "tiles.csv", tiles, error) ||
        !fusion::batch::WriteRunInfo(runInfoPath, runInfo, error)) {
        std::cerr << "Error: " << error << "\n";
        return kExitCouldNotRun;
    }
    for (const auto& file : inputFiles) inputFileLog.RecordHeader(file);

    if (isPlanOnly) {
        size_t numWithInput = 0;
        size_t numSelected = 0;
        size_t numFinished = 0;
        for (const auto& tile : tiles) {
            if (!inputKeyOf(tile).empty()) ++numWithInput;
            if (!isSelected(tile.name)) continue;
            ++numSelected;
            if (isFinishedTile(tile)) ++numFinished;
        }
        std::cout << "[Pipeline] Plan: " << tiles.size() << " tile(s), " << numWithInput << " with input; "
                  << numFinished << " finished, " << (numSelected - numFinished) << " to process. Written to "
                  << processingDir.u8string() << "\n";
        return kExitOk;
    }

    // 10. Prepare the folder for processing.
    //  - from here on every way out records the run's state
    std::error_code ec;
    std::filesystem::remove(stopRequestPath, ec);
    auto finishRun = [&](const std::string& runState, const std::string& message, int exitCode) -> int {
        runInfo.state = runState;
        runInfo.message = message;
        std::string writeError;
        if (!fusion::batch::WriteRunInfo(runInfoPath, runInfo, writeError)) {
            std::cerr << "Error: " << writeError << "\n";
            if (exitCode == kExitOk) exitCode = kExitCouldNotRun;
        }
        std::error_code removeError;
        std::filesystem::remove(stopRequestPath, removeError);
        fusion::batch::StatusMessenger::Instance().SendStatus(message);
        return exitCode;
    };
    if (isFullRebuild && !state.StartOver()) {
        return finishRun("stopped", "Could not set the earlier pipeline_state.csv aside; is it open in another program?", kExitCouldNotRun);
    }
    //  - point files left by a run that was stopped by force
    if (std::filesystem::is_directory(jobOpts.splitDir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(jobOpts.splitDir)) {
            if (entry.path().extension() == ".pts") std::filesystem::remove(entry.path(), ec);
        }
    }
    fusion::batch::StatusMessenger::Instance().SetLogFile(processingDir / "pipeline.log");
    fusion::batch::StatusMessenger::Instance().SendStatus("Starting pipeline: " + parser.GetOption("pipeline").value_or(parser.GetOption("tool").value_or("")));

    // 11. Per-tile task: Stage 0 clip, then chain the requested stages.
    //  - BatchPipeline splits shared input files only for tiles whose Stage 0
    //    clip is not already done
    auto needsPoints = [&](const fusion::batch::TileInfo& tile) -> bool { return findNeeds(tile).needsClip; };

    // Runs one step of a tile: records that it started, does the work, and
    // records how it ended. An error raised by the work is that step's failure.
    struct StepOutcome {
        StageStatus status{StageStatus::Failed};
        int exitCode{0};
        std::string message;
    };
    auto runStep = [&](const fusion::batch::TileInfo& tile, const std::string& stageName,
                       const std::filesystem::path& outputPath, const std::function<StepOutcome()>& work) -> StageStatus {
        StageResult result;
        result.tile = tile.name;
        result.stage = stageName;
        result.status = StageStatus::Running;
        result.outputPath = outputPath.u8string();
        result.startedAt = fusion::batch::CurrentTimestamp();
        result.settingsKey = plan.KeyOf(stageName);
        result.inputKey = inputKeyOf(tile);
        state.Record(result);

        StepOutcome outcome;
        try {
            outcome = work();
        } catch (const std::exception& problem) {
            outcome = {StageStatus::Failed, 1, problem.what()};
        } catch (...) {
            outcome = {StageStatus::Failed, 1, "unknown error"};
        }

        result.status = outcome.status;
        result.exitCode = outcome.exitCode;
        result.message = outcome.message;
        result.finishedAt = fusion::batch::CurrentTimestamp();
        state.Record(result);
        if (outcome.status == StageStatus::Failed) {
            fusion::batch::StatusMessenger::Instance().SendStatus("[" + tile.name + "] stage \"" + stageName + "\" failed: " + outcome.message);
        }
        return outcome.status;
    };

    auto tileTask = [&](const fusion::batch::TileInfo& tile, const fusion::batch::PipelineJobOptions&) -> bool {
        // A. what earlier runs left to do
        TileNeeds needs = findNeeds(tile);
        std::filesystem::path logPath = tileDirOf(tile) / "log.txt";

        // B. Stage 0: buffered clip, resumable exactly like every other stage.
        if (needs.needsClip) {
            StageStatus clipStatus = runStep(tile, kClipStage, clipPathOf(tile), [&]() -> StepOutcome {
                std::filesystem::create_directories(tileDirOf(tile));
                ClipOutcome clip = isRasterInput
                    ? MaterializeTileRasterClip(rasterInputPath, rasterInputInfo, tile, clipPathOf(tile))
                    : MaterializeTileClip(inputPath, tile, crsPlan, convertedFiles, clipPathOf(tile));
                return {clip.status, clip.status == StageStatus::Failed ? 1 : 0, clip.message};
            });
            if (clipStatus == StageStatus::NoData) return true;
            if (clipStatus == StageStatus::Failed) return false;
        }

        // C. the requested stages, in order
        for (size_t stage_i = 0; stage_i < plan.stages.size(); ++stage_i) {
            if (!needs.needsStage[stage_i]) continue;
            const PlannedStage& stage = plan.stages[stage_i];
            StageStatus stageStatus = runStep(tile, stage.name, resultPathOf(tile, stage), [&]() -> StepOutcome {
                // run the tool on the file its source stage passed on
                std::filesystem::path sourcePath = passedOnPathOf(tile, stage.source);
                std::optional<std::filesystem::path> groundPath;
                if (!stage.groundSource.empty()) groundPath = passedOnPathOf(tile, stage.groundSource);
                std::filesystem::path toolOutputPath = toolOutputPathOf(tile, stage);
                ToolCommand command = FindToolCommand(toolsDir, *stage.spec);
                std::vector<std::string> args = command.leadingArguments;
                auto toolArgs = stage.spec->buildArgs(sourcePath, groundPath, toolOutputPath, stage.options);
                args.insert(args.end(), toolArgs.begin(), toolArgs.end());
                auto process = fusion::batch::RunProcess(command.program, args, logPath);
                if (!process.launched) return {StageStatus::Failed, -1, "could not start " + stage.spec->exeName};
                if (process.exitCode != 0) {
                    return {StageStatus::Failed, process.exitCode, stage.spec->exeName + " ended with exit code " +
                            std::to_string(process.exitCode) + "; see " + logPath.u8string()};
                }

                // trim the result to the tile
                if (stage.spec->outputKind == ArtifactKind::Raster) {
                    if (!fusion::raster::GDALRaster::CropToExtent(passedOnPathOf(tile, stage.name), resultPathOf(tile, stage),
                                                                  tile.minX, tile.minY, tile.maxX, tile.maxY)) {
                        return {StageStatus::Failed, 0, "the output raster could not be trimmed to the tile"};
                    }
                } else if (stage.spec->outputKind == ArtifactKind::Table) {
                    FilterAndPrefixTreeTopTable(resultPathOf(tile, stage), tile);
                }
                if (stage.name == "treeseg") PrefixTreeIdColumn(TreesegTablePath(toolOutputPath), tile.name);
                if (!std::filesystem::exists(resultPathOf(tile, stage))) {
                    return {StageStatus::Failed, 0, stage.spec->exeName + " wrote no output"};
                }
                return {StageStatus::Done, 0, ""};
            });
            if (stageStatus != StageStatus::Done) return false;
        }
        return true;
    };

    // 12. Run the tiles until they are finished, a stop is requested, or the
    //     state file cannot be written.
    std::atomic<bool> isStopRequested{false};
    std::atomic<size_t> numTilesStarted{0};

    //  - tiles that no input file covers are settled here, so a large area
    //    with few files costs little more than the tiles it has points for
    batch.KeepTiles([&](const fusion::batch::TileInfo& tile) -> bool {
        if (!isSelected(tile.name)) return false;
        if (!inputKeyOf(tile).empty()) return !isFinishedTile(tile);
        if (isKnownEmpty(tile)) return false;
        StageResult result;
        result.tile = tile.name;
        result.stage = kClipStage;
        result.status = StageStatus::NoData;
        result.startedAt = fusion::batch::CurrentTimestamp();
        result.finishedAt = result.startedAt;
        result.settingsKey = plan.clipKey;
        result.message = "no input file covers the tile";
        state.Record(result);
        return false;
    });
    const size_t numTilesToRun = batch.GetTiles().size();
    std::cout << "[Pipeline] " << tiles.size() << " tile(s) in the run, " << numTilesToRun << " to process.\n";

    auto shouldStop = [&]() -> bool {
        std::error_code existsError;
        if (!isStopRequested && std::filesystem::exists(stopRequestPath, existsError)) isStopRequested = true;
        return isStopRequested || state.HasWriteError();
    };
    batch.ExecutePipeline(
        [&](const fusion::batch::TileInfo& tile, const fusion::batch::PipelineJobOptions& opts) {
            ++numTilesStarted;
            return tileTask(tile, opts);
        }, needsPoints, shouldStop);

    // 12b. Copy point-read results from the LAS reader log into input_files.csv.
    //      Only files in inputFiles are copied, so temporary per-tile clips are
    //      left out. Healthy partial COPC reads stay "ok" rather than being
    //      marked damaged for reading fewer points than the whole header count.
    std::unordered_map<std::string, size_t> inputFileIndex;
    for (size_t i = 0; i < inputFiles.size(); ++i) {
        inputFileIndex[inputFiles[i].path.u8string()] = i;
    }
    for (const auto& rec : fusion::lidar::InputFileLog::Instance().Files()) {
        if (!rec.isReadAttempted && rec.status == fusion::lidar::InputFileStatus::Ok) continue;
        std::error_code normEc;
        std::string key = std::filesystem::absolute(rec.path, normEc).lexically_normal().u8string();
        auto found = inputFileIndex.find(key);
        if (found == inputFileIndex.end()) continue;
        const InputFileFacts& file = inputFiles[found->second];
        if (rec.status == fusion::lidar::InputFileStatus::Damaged) {
            inputFileLog.RecordPointsRead(file, rec.pointsRead, rec.message, true);
        } else if (rec.status == fusion::lidar::InputFileStatus::Ok && !rec.isPartialRead) {
            inputFileLog.RecordPointsRead(file, rec.pointsRead, rec.message);
        } else if (rec.status == fusion::lidar::InputFileStatus::Unreadable) {
            InputFileFacts unreadable = file;
            unreadable.isReadable = false;
            if (!rec.message.empty()) unreadable.message = rec.message;
            inputFileLog.RecordHeader(unreadable);
        }
    }

    if (state.HasWriteError()) {
        return finishRun("stopped", "Stopped: " + statePath.u8string() + " could not be written; is the disk full?", kExitCouldNotRun);
    }
    //  - a request that came after the last tile had started changes nothing
    if (isStopRequested && numTilesStarted < numTilesToRun) {
        return finishRun("stopped", "Stopped on request. Run the same command again to continue.", kExitStopped);
    }

    // 13. Finalize each stage: mosaic rasters, concatenate tables, leave
    //     point-cloud outputs where they are.
    //  - only results made with this run's settings and inputs are used, in
    //    tile order, so the joined tables are the same on every run
    std::vector<std::string> finalizeProblems;
    bool isOnlyCopyInProcessing = false;
    for (const auto& stage : plan.stages) {
        std::vector<std::filesystem::path> donePaths;
        std::vector<std::filesystem::path> crownTablePaths;
        for (const auto& tile : tiles) {
            auto result = state.Find(tile.name, stage.name);
            bool isUsable = result && result->status == StageStatus::Done && result->settingsKey == stage.settingsKey &&
                            result->inputKey == inputKeyOf(tile);
            if (!isUsable) continue;
            donePaths.push_back(resultPathOf(tile, stage));
            if (stage.name == "treeseg") {
                std::filesystem::path tablePath = TreesegTablePath(toolOutputPathOf(tile, stage));
                if (std::filesystem::exists(tablePath)) crownTablePaths.push_back(tablePath);
            }
        }
        if (donePaths.empty()) continue;

        if (stage.spec->outputKind == ArtifactKind::Raster) {
            std::filesystem::path vrtPath = outputDir / (stage.name + ".vrt");
            bool isMerged = false;
            if (fusion::raster::GDALRaster::BuildVRT(vrtPath, donePaths)) {
                std::cout << "[Pipeline] " << stage.name << ": mosaicked " << donePaths.size() << " tile(s) -> " << vrtPath << "\n";
                if (alsoMerge) {
                    std::filesystem::path mergedPath = outputDir / (stage.name + "_merged.tif");
                    isMerged = fusion::raster::GDALRaster::MergeVRTToGeoTIFF(vrtPath, mergedPath);
                    if (isMerged) std::cout << "[Pipeline] " << stage.name << ": merged -> " << mergedPath << "\n";
                    else finalizeProblems.push_back("could not write " + mergedPath.u8string());
                }
            } else {
                finalizeProblems.push_back("could not write " + vrtPath.u8string());
            }
            if (!isMerged) isOnlyCopyInProcessing = true;
            if (!crownTablePaths.empty()) {
                std::filesystem::path outCsv = outputDir / "treeseg_table_all.csv";
                if (!ConcatenateCsvFiles(crownTablePaths, outCsv)) finalizeProblems.push_back("could not write " + outCsv.u8string());
                else std::cout << "[Pipeline] treeseg: concatenated " << crownTablePaths.size() << " crown-summary table(s) -> " << outCsv << "\n";
            }
        } else if (stage.spec->outputKind == ArtifactKind::Table) {
            std::filesystem::path outCsv = outputDir / (stage.name + "_all.csv");
            if (!ConcatenateCsvFiles(donePaths, outCsv)) finalizeProblems.push_back("could not write " + outCsv.u8string());
            else std::cout << "[Pipeline] " << stage.name << ": concatenated " << donePaths.size() << " table(s) -> " << outCsv << "\n";
        } else {
            isOnlyCopyInProcessing = true;
            std::cout << "[Pipeline] " << stage.name << ": " << donePaths.size() << " per-tile point cloud file(s) left in " << processingDir << "\n";
        }
    }

    // 14. Count what went wrong, and say so.
    size_t numFailedTiles = 0;
    size_t numEmptyTiles = 0;
    for (const auto& tile : tiles) {
        bool isFailed = false;
        if (inputKeyOf(tile).empty()) {
            ++numEmptyTiles;
            continue;
        }
        for (const auto& stageName : runInfo.stages) {
            auto result = state.Find(tile.name, stageName);
            if (!result) continue;
            if (result->status == StageStatus::Failed) isFailed = true;
            if (stageName == kClipStage && result->status == StageStatus::NoData) ++numEmptyTiles;
        }
        if (isFailed) ++numFailedTiles;
    }
    size_t numProblemFiles = 0;
    for (const auto& file : inputFiles) {
        if (inputFileLog.HasProblem(file)) ++numProblemFiles;
    }
    if (numEmptyTiles > 0) std::cout << "[Pipeline] " << numEmptyTiles << " tile(s) have no input data.\n";
    for (const auto& problem : finalizeProblems) std::cerr << "Error: " << problem << "\n";

    if (!finalizeProblems.empty()) {
        return finishRun("finished_with_failures", "Every tile was processed, but " + finalizeProblems.front() + ".", kExitCouldNotRun);
    }
    if (numFailedTiles > 0 || numProblemFiles > 0) {
        if (cleanupAfter) std::cout << "[Pipeline] /cleanup requested but the run had failures -- keeping " << processingDir << " for /retryfailed.\n";
        return finishRun("finished_with_failures",
            "Pipeline completed with failures: " + std::to_string(numFailedTiles) + " tile(s) failed, " +
            std::to_string(numProblemFiles) + " input file(s) damaged or unreadable.", kExitHadFailures);
    }

    // 15. Remove the processing folder when asked, unless it holds results
    //     that exist nowhere else.
    int exitCode = finishRun("finished", "Pipeline completed successfully.", kExitOk);
    if (cleanupAfter && isOnlyCopyInProcessing) {
        std::cout << "[Pipeline] /cleanup requested, but " << processingDir << " holds the tiles behind a .vrt or a stage's point files, "
                     "so it is kept. Add /merge to get single GeoTIFFs that do not need it.\n";
    } else if (cleanupAfter && exitCode == kExitOk) {
        state.Close();
        inputFileLog.Close();
        folderLock.Release();
        fusion::batch::StatusMessenger::Instance().SetLogFile({});
        std::filesystem::remove_all(processingDir, ec);
        std::cout << "[Pipeline] /cleanup: removed " << processingDir << "\n";
    }
    return exitCode;
}

int main(int argc, char* argv[]) {
    // a tool that crashes must end, not wait behind an error window for
    // someone to click it; the tools inherit this setting
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    try {
        return RunPipeline(argc, argv);
    } catch (const std::exception& problem) {
        std::cerr << "Error: " << problem.what() << "\n";
    }
    return kExitCouldNotRun;
}
