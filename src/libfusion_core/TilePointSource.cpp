#include "fusion/batch/TilePointSource.h"
#include "fusion/lidar/InputFileLog.h"
#include "fusion/lidar/InputResolver.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>

namespace fusion::batch {

namespace {

// Split files hold PointRecord structs exactly as they sit in memory, so a
// point read back from one is identical to the point first decoded from
// the input file. They are written and read by the same running program
// and never outlive it, so the layout never needs to be portable.
static_assert(std::is_trivially_copyable_v<fusion::lidar::PointRecord>,
              "split files store PointRecord as raw bytes");

// Points held per tile before they are appended to its split file. The
// total across one input file's tiles stays near 32 MB.
constexpr size_t kSplitBufferBytes = 32u * 1024u * 1024u;
constexpr size_t kMinBufferPoints = 1024;
constexpr size_t kReadChunkPoints = 8192;

bool PointInBufferedExtent(const fusion::lidar::PointRecord& pt, const TileInfo& tile) {
    return pt.x >= tile.bufferedMinX && pt.x <= tile.bufferedMaxX &&
           pt.y >= tile.bufferedMinY && pt.y <= tile.bufferedMaxY;
}

// One input file to split, and the tiles (indexes into the block) that
// take its points.
struct SplitJob {
    size_t fileIndex{0};
    std::vector<size_t> tileIndexes;
};

// Appends a buffer of points to a split file and empties the buffer.
bool AppendPoints(const std::filesystem::path& path, std::vector<fusion::lidar::PointRecord>& buffer) {
    if (buffer.empty()) return true;
    std::ofstream out(path, std::ios::binary | std::ios::app);
    if (!out.is_open()) return false;
    out.write(reinterpret_cast<const char*>(buffer.data()),
              static_cast<std::streamsize>(buffer.size() * sizeof(fusion::lidar::PointRecord)));
    bool ok = out.good();
    buffer.clear();
    return ok;
}

// Reads one input file once and writes each point to the split file of
// every job tile whose buffered extent holds it. A failure opening or writing
// one tile's split file marks only that tile in tileOk so healthy sibling
// tiles sharing this input file still complete.
void RunSplitJob(const SplitJob& job, const std::vector<InputFileInfo>& files, const std::vector<TileInfo>& blockTiles,
                 const fusion::lidar::Reprojection& reprojection, std::vector<char>& tileOk) {
    const InputFileInfo& file = files[job.fileIndex];
    size_t numTiles = job.tileIndexes.size();
    tileOk.assign(numTiles, 1);

    //1. find each job tile's split file, and start every one empty
    //  - an existing file from an interrupted earlier run is overwritten
    //  - every split file exists afterwards, so a missing one means failure
    std::vector<std::filesystem::path> splitPaths(numTiles);
    size_t numOpen = 0;
    for (size_t t = 0; t < numTiles; ++t) {
        const TileInfo& tile = blockTiles[job.tileIndexes[t]];
        for (const auto& src : tile.inputs) {
            if (src.inputFile == file.path) splitPaths[t] = src.splitPath;
        }
        std::ofstream out(splitPaths[t], std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            tileOk[t] = 0;
            continue;
        }
        ++numOpen;
    }
    if (numOpen == 0) return;

    //2. index the job tiles by column and row
    //  - tiles in one column share their x edges and tiles in one row share
    //    their y edges, so a point is matched against the few columns and
    //    rows first rather than against every tile
    std::vector<std::pair<double, double>> colEdges;
    std::vector<std::pair<double, double>> rowEdges;
    for (size_t idx : job.tileIndexes) {
        const TileInfo& tile = blockTiles[idx];
        std::pair<double, double> col{tile.bufferedMinX, tile.bufferedMaxX};
        std::pair<double, double> row{tile.bufferedMinY, tile.bufferedMaxY};
        if (std::find(colEdges.begin(), colEdges.end(), col) == colEdges.end()) colEdges.push_back(col);
        if (std::find(rowEdges.begin(), rowEdges.end(), row) == rowEdges.end()) rowEdges.push_back(row);
    }
    std::vector<int> tileAt(colEdges.size() * rowEdges.size(), -1);
    for (size_t t = 0; t < numTiles; ++t) {
        const TileInfo& tile = blockTiles[job.tileIndexes[t]];
        size_t c = std::find(colEdges.begin(), colEdges.end(), std::make_pair(tile.bufferedMinX, tile.bufferedMaxX)) - colEdges.begin();
        size_t r = std::find(rowEdges.begin(), rowEdges.end(), std::make_pair(tile.bufferedMinY, tile.bufferedMaxY)) - rowEdges.begin();
        tileAt[c * rowEdges.size() + r] = static_cast<int>(t);
    }

    //3. open the input file
    //  - an unreadable file gives no points, as the tile loops have always
    //    skipped a file they cannot open
    //  - the points are converted as they are read, so they are split by
    //    their coordinates in the target CRS
    fusion::lidar::LASReader reader;
    std::string openMessage;
    if (!OpenInputFile(reader, file.path, reprojection, openMessage)) return;

    //4. read every point once and buffer it for each healthy tile that holds it
    size_t bufferPoints = (std::max)(kMinBufferPoints, kSplitBufferBytes / sizeof(fusion::lidar::PointRecord) / numOpen);
    std::vector<std::vector<fusion::lidar::PointRecord>> buffers(numTiles);
    for (size_t t = 0; t < numTiles; ++t) {
        if (tileOk[t]) buffers[t].reserve(bufferPoints);
    }

    size_t activeTiles = numOpen;
    std::vector<size_t> matchedCols;
    fusion::lidar::PointRecord pt;
    while (activeTiles > 0 && reader.ReadNextPoint(pt)) {
        matchedCols.clear();
        for (size_t c = 0; c < colEdges.size(); ++c) {
            if (pt.x >= colEdges[c].first && pt.x <= colEdges[c].second) matchedCols.push_back(c);
        }
        if (matchedCols.empty()) continue;
        for (size_t r = 0; r < rowEdges.size(); ++r) {
            if (pt.y < rowEdges[r].first || pt.y > rowEdges[r].second) continue;
            for (size_t c : matchedCols) {
                int t = tileAt[c * rowEdges.size() + r];
                if (t < 0 || !tileOk[t]) continue;
                //  - the same inclusive test a direct read applies
                if (!PointInBufferedExtent(pt, blockTiles[job.tileIndexes[t]])) continue;
                buffers[t].push_back(pt);
                if (buffers[t].size() >= bufferPoints && !AppendPoints(splitPaths[t], buffers[t])) {
                    tileOk[t] = 0;
                    buffers[t].clear();
                    --activeTiles;
                }
            }
        }
    }
    reader.Close();

    //5. write what is left in the buffers
    for (size_t t = 0; t < numTiles; ++t) {
        if (!tileOk[t]) continue;
        if (!AppendPoints(splitPaths[t], buffers[t])) {
            tileOk[t] = 0;
        }
    }
}

} // namespace

bool OpenInputFile(fusion::lidar::LASReader& reader, const std::filesystem::path& path,
                   const fusion::lidar::Reprojection& reprojection, std::string& message) {
    if (!reader.Open(path)) return false;
    if (!reprojection.IsActive()) return true;
    if (!reader.SetReprojection(reprojection, message)) {
        // the file's points cannot be used, so the run must name it
        fusion::lidar::InputFileRecord record;
        record.path = path;
        record.status = fusion::lidar::InputFileStatus::Unreadable;
        record.pointsExpected = reader.GetPointCount();
        record.message = "its coordinates could not be converted: " + message;
        fusion::lidar::InputFileLog::Instance().Report(record);
        reader.Close();
        return false;
    }
    return true;
}

std::vector<InputFileInfo> ScanInputFiles(const std::filesystem::path& inputPath,
                                          const fusion::lidar::Reprojection& reprojection,
                                          int numThreads) {
    std::vector<std::filesystem::path> paths = fusion::lidar::ResolveInputFiles({inputPath.string()});
    if (paths.empty()) return {};

    int defaultThreads = static_cast<int>(std::thread::hardware_concurrency());
    if (defaultThreads <= 0) defaultThreads = 4;
    int workerCount = numThreads > 0 ? numThreads : (std::min)(16, defaultThreads);
    workerCount = (std::max)(1, (std::min)(workerCount, static_cast<int>(paths.size())));

    std::vector<InputFileInfo> results(paths.size());
    std::vector<char> ok(paths.size(), 0);
    std::atomic<size_t> nextIndex{0};

    auto scanWorker = [&]() {
        while (true) {
            size_t i = nextIndex.fetch_add(1);
            if (i >= paths.size()) break;
            fusion::lidar::LASReader reader;
            std::string openMessage;
            if (!OpenInputFile(reader, paths[i], reprojection, openMessage)) continue;
            const auto& h = reader.GetHeader();
            InputFileInfo& info = results[i];
            info.path = paths[i];
            info.minX = h.minX;
            info.maxX = h.maxX;
            info.minY = h.minY;
            info.maxY = h.maxY;
            info.isCOPC = reader.IsCOPC();
            info.pointFormat = h.pointFormat;
            reader.Close();
            ok[i] = 1;
        }
    };

    if (workerCount == 1) {
        scanWorker();
    } else {
        std::vector<std::thread> workers;
        workers.reserve(static_cast<size_t>(workerCount));
        for (int w = 0; w < workerCount; ++w) {
            workers.emplace_back(scanWorker);
        }
        for (auto& worker : workers) worker.join();
    }

    std::vector<InputFileInfo> files;
    files.reserve(paths.size());
    for (size_t i = 0; i < paths.size(); ++i) {
        if (ok[i]) files.push_back(std::move(results[i]));
    }
    return files;
}

bool InputOverlapsTile(const InputFileInfo& file, const TileInfo& tile) {
    return !(file.maxX < tile.bufferedMinX || file.minX > tile.bufferedMaxX ||
             file.maxY < tile.bufferedMinY || file.minY > tile.bufferedMaxY);
}

std::vector<std::vector<TileInfo>> GroupTilesIntoBlocks(const std::vector<TileInfo>& tiles, const TileGridSpec& spec,
                                                       const std::vector<InputFileInfo>& files,
                                                       size_t maxTilesPerBlock) {
    //1. widest and tallest plain LAS/LAZ file (COPC files are never split)
    double maxFileWidth = 0.0;
    double maxFileHeight = 0.0;
    for (const auto& f : files) {
        if (f.isCOPC) continue;
        maxFileWidth = (std::max)(maxFileWidth, f.maxX - f.minX);
        maxFileHeight = (std::max)(maxFileHeight, f.maxY - f.minY);
    }
    if (maxFileWidth <= 0.0 && maxFileHeight <= 0.0) return {tiles};
    if (spec.tileSizeX <= 0.0 || spec.tileSizeY <= 0.0) return {tiles};

    //2. block size in tiles: about two file widths, at least two tiles each
    //   way, and no more than maxTilesPerBlock tiles
    long long blockCols = (std::max)(2LL, static_cast<long long>(std::ceil(2.0 * maxFileWidth / spec.tileSizeX)));
    long long blockRows = (std::max)(2LL, static_cast<long long>(std::ceil(2.0 * maxFileHeight / spec.tileSizeY)));
    long long maxTiles = (std::max)(static_cast<long long>(maxTilesPerBlock), 1LL);
    while (blockCols * blockRows > maxTiles) {
        if (blockCols >= blockRows && blockCols > 1) --blockCols;
        else if (blockRows > 1) --blockRows;
        else break;
    }

    //3. give each tile its block from its column and row in the tile grid
    std::map<std::pair<long long, long long>, std::vector<TileInfo>> byBlock;
    for (const auto& tile : tiles) {
        long long col = std::llround((tile.minX - spec.minX) / spec.tileSizeX);
        long long row = std::llround((tile.minY - spec.minY) / spec.tileSizeY);
        byBlock[{col / blockCols, row / blockRows}].push_back(tile);
    }

    //4. blocks in order of their first tile, tiles in tile-ID order
    std::vector<std::vector<TileInfo>> blocks;
    for (auto& [key, blockTiles] : byBlock) {
        std::sort(blockTiles.begin(), blockTiles.end(),
                  [](const TileInfo& a, const TileInfo& b) { return a.tileID < b.tileID; });
        blocks.push_back(std::move(blockTiles));
    }
    std::sort(blocks.begin(), blocks.end(),
              [](const std::vector<TileInfo>& a, const std::vector<TileInfo>& b) { return a.front().tileID < b.front().tileID; });
    return blocks;
}

bool SplitInputsForTiles(std::vector<TileInfo>& blockTiles, const std::vector<InputFileInfo>& files,
                         const std::vector<bool>& needsPoints, const std::filesystem::path& splitDir,
                         int numThreads, std::string& error,
                         const fusion::lidar::Reprojection& reprojection) {
    //1. start every tile with no inputs
    for (auto& tile : blockTiles) {
        tile.inputs.clear();
        tile.inputsAssigned = true;
        tile.inputsFailed = false;
    }

    //2. for each input file, list the tiles it overlaps, and split it when
    //   it is a plain LAS/LAZ file shared by two or more tiles that read points
    std::vector<SplitJob> jobs;
    for (size_t fi = 0; fi < files.size(); ++fi) {
        const InputFileInfo& file = files[fi];
        std::vector<size_t> overlapping;
        std::vector<size_t> readers;
        for (size_t t = 0; t < blockTiles.size(); ++t) {
            if (!InputOverlapsTile(file, blockTiles[t])) continue;
            overlapping.push_back(t);
            if (t < needsPoints.size() && needsPoints[t]) readers.push_back(t);
        }
        bool split = !file.isCOPC && readers.size() >= 2;

        for (size_t t : overlapping) {
            TileInputSource src;
            src.inputFile = file.path;
            bool tileReads = std::find(readers.begin(), readers.end(), t) != readers.end();
            if (split && tileReads) {
                src.splitPath = splitDir / (blockTiles[t].name + "_" + std::to_string(fi) + ".pts");
            }
            blockTiles[t].inputs.push_back(src);
        }
        if (split) jobs.push_back({fi, readers});
    }
    if (jobs.empty()) return true;

    //3. split the shared files in parallel, one input file per worker at a time
    std::error_code ec;
    std::filesystem::create_directories(splitDir, ec);
    std::vector<std::vector<char>> jobTileOk(jobs.size());
    std::vector<std::string> jobProblem(jobs.size());
    std::atomic<size_t> nextJob{0};
    int workerCount = (std::max)(1, (std::min)(numThreads, static_cast<int>(jobs.size())));
    std::vector<std::thread> workers;
    for (int w = 0; w < workerCount; ++w) {
        workers.emplace_back([&]() {
            while (true) {
                size_t j = nextJob.fetch_add(1);
                if (j >= jobs.size()) break;
                // an error that escaped this thread would end the whole run;
                // here it fails only the tiles that share this file
                try {
                    RunSplitJob(jobs[j], files, blockTiles, reprojection, jobTileOk[j]);
                } catch (const std::exception& problem) {
                    jobTileOk[j].assign(jobs[j].tileIndexes.size(), 0);
                    jobProblem[j] = problem.what();
                } catch (...) {
                    jobTileOk[j].assign(jobs[j].tileIndexes.size(), 0);
                    jobProblem[j] = "unknown error";
                }
            }
        });
    }
    for (auto& worker : workers) worker.join();

    //4. mark only the tiles whose split failed, so healthy sibling tiles
    //   complete normally while affected tiles fail instead of reading
    //   missing points
    bool allOk = true;
    for (size_t j = 0; j < jobs.size(); ++j) {
        size_t failedCount = 0;
        for (size_t t = 0; t < jobs[j].tileIndexes.size(); ++t) {
            if (t < jobTileOk[j].size() && jobTileOk[j][t]) continue;
            blockTiles[jobs[j].tileIndexes[t]].inputsFailed = true;
            ++failedCount;
        }
        if (failedCount == 0) continue;
        allOk = false;
        if (!error.empty()) error += "; ";
        error += "could not write split point files for " + files[jobs[j].fileIndex].path.u8string() + " in " +
                 splitDir.u8string() + " (" + std::to_string(failedCount) + " of " +
                 std::to_string(jobs[j].tileIndexes.size()) + " tile(s) affected";
        if (!jobProblem[j].empty()) error += ": " + jobProblem[j];
        error += ")";
    }
    return allOk;
}

bool ForEachTilePoint(const TileInfo& tile, const std::filesystem::path& inputPath,
                      const std::function<void(const fusion::lidar::LASHeaderInfo&)>& onInputFile,
                      const std::function<void(const fusion::lidar::PointRecord&)>& onPoint,
                      const fusion::lidar::Reprojection& reprojection) {
    //1. without assigned inputs, read every overlapping input file directly
    std::vector<TileInputSource> inputs = tile.inputs;
    if (!tile.inputsAssigned) {
        inputs.clear();
        for (const auto& file : ScanInputFiles(inputPath, reprojection)) {
            if (InputOverlapsTile(file, tile)) inputs.push_back({file.path, {}});
        }
    }
    if (tile.inputsFailed) return false;

    //2. read each input file's points, directly or from its split file
    for (const auto& src : inputs) {
        fusion::lidar::LASReader reader;
        std::string openMessage;
        if (!OpenInputFile(reader, src.inputFile, reprojection, openMessage)) continue;
        if (onInputFile) onInputFile(reader.GetHeader());

        //  - COPC files seek to the chunks overlapping the extent; a plain
        //    file is read in full and filtered
        if (src.splitPath.empty()) {
            reader.ReadPointsInExtent(tile.bufferedMinX, tile.bufferedMinY, tile.bufferedMaxX, tile.bufferedMaxY, onPoint);
            reader.Close();
            continue;
        }
        reader.Close();

        //  - a split file already holds only this tile's points, in file order
        std::ifstream in(src.splitPath, std::ios::binary);
        if (!in.is_open()) return false;
        std::vector<fusion::lidar::PointRecord> chunk(kReadChunkPoints);
        while (in) {
            in.read(reinterpret_cast<char*>(chunk.data()),
                    static_cast<std::streamsize>(chunk.size() * sizeof(fusion::lidar::PointRecord)));
            std::streamsize bytes = in.gcount();
            if (bytes % static_cast<std::streamsize>(sizeof(fusion::lidar::PointRecord)) != 0) return false;
            size_t count = static_cast<size_t>(bytes) / sizeof(fusion::lidar::PointRecord);
            for (size_t i = 0; i < count; ++i) onPoint(chunk[i]);
        }
    }
    return true;
}

void RemoveSplitFiles(const std::vector<TileInfo>& blockTiles) {
    for (const auto& tile : blockTiles) {
        for (const auto& src : tile.inputs) {
            if (src.splitPath.empty()) continue;
            std::error_code ec;
            std::filesystem::remove(src.splitPath, ec);
        }
    }
}

} // namespace fusion::batch
