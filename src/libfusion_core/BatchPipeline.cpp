#include "fusion/batch/BatchPipeline.h"
#include "fusion/batch/TilePointSource.h"
#include "fusion/lidar/InputResolver.h"
#include "fusion/lidar/LASPointCloud.h"
#include "fusion/table/TableWriter.h"

#include <thread>
#include <future>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cmath>
#include <limits>

namespace fusion::batch {

// The number of a fixed tile's column or row, written with at least four
// digits ("0012", "-0003").
static std::string FixedTileIndexText(long long index) {
    std::ostringstream ss;
    ss << std::internal << std::setfill('0') << std::setw(index < 0 ? 5 : 4) << index;
    return ss.str();
}

// The first and one-past-last fixed tile that cover [low, high]. An edge
// within a millionth of a tile of a tile boundary counts as on it, so rounding
// in the last digits never adds an empty row of tiles.
static std::pair<long long, long long> FixedTileRange(double low, double high, double origin, double tileSize) {
    long long first = static_cast<long long>(std::floor((low - origin) / tileSize + 1e-6));
    long long end = static_cast<long long>(std::ceil((high - origin) / tileSize - 1e-6));
    return {first, (std::max)(end, first + 1)};
}

void TileGridManager::SnapToFixedTiles(TileGridSpec& spec) {
    auto [firstCol, endCol] = FixedTileRange(spec.minX, spec.maxX, spec.originX, spec.tileSizeX);
    auto [firstRow, endRow] = FixedTileRange(spec.minY, spec.maxY, spec.originY, spec.tileSizeY);
    spec.minX = spec.originX + firstCol * spec.tileSizeX;
    spec.maxX = spec.originX + endCol * spec.tileSizeX;
    spec.minY = spec.originY + firstRow * spec.tileSizeY;
    spec.maxY = spec.originY + endRow * spec.tileSizeY;
}

// Full tiles named by their column and row from the grid's origin.
static std::vector<TileInfo> GenerateFixedTiles(const TileGridSpec& spec) {
    std::vector<TileInfo> tiles;
    auto [firstCol, endCol] = FixedTileRange(spec.minX, spec.maxX, spec.originX, spec.tileSizeX);
    auto [firstRow, endRow] = FixedTileRange(spec.minY, spec.maxY, spec.originY, spec.tileSizeY);
    for (long long col = firstCol; col < endCol; ++col) {
        for (long long row = firstRow; row < endRow; ++row) {
            TileInfo info;
            info.tileID = static_cast<int>(tiles.size()) + 1;
            info.name = "tile_c" + FixedTileIndexText(col) + "_r" + FixedTileIndexText(row);
            info.minX = spec.originX + col * spec.tileSizeX;
            info.maxX = spec.originX + (col + 1) * spec.tileSizeX;
            info.minY = spec.originY + row * spec.tileSizeY;
            info.maxY = spec.originY + (row + 1) * spec.tileSizeY;
            info.bufferedMinX = info.minX - spec.bufferDistance;
            info.bufferedMaxX = info.maxX + spec.bufferDistance;
            info.bufferedMinY = info.minY - spec.bufferDistance;
            info.bufferedMaxY = info.maxY + spec.bufferDistance;
            tiles.push_back(info);
        }
    }
    return tiles;
}

std::vector<TileInfo> TileGridManager::GenerateTiles(const TileGridSpec& spec) {
    if (spec.hasFixedTiles) return GenerateFixedTiles(spec);

    std::vector<TileInfo> tiles;
    int tileID = 1;

    for (double x = spec.minX; x < spec.maxX; x += spec.tileSizeX) {
        for (double y = spec.minY; y < spec.maxY; y += spec.tileSizeY) {
            TileInfo info;
            info.tileID = tileID++;
            std::ostringstream ss;
            ss << "tile_" << std::setw(4) << std::setfill('0') << info.tileID;
            info.name = ss.str();

            info.minX = x;
            info.maxX = std::min(x + spec.tileSizeX, spec.maxX);
            info.minY = y;
            info.maxY = std::min(y + spec.tileSizeY, spec.maxY);

            info.bufferedMinX = info.minX - spec.bufferDistance;
            info.bufferedMaxX = info.maxX + spec.bufferDistance;
            info.bufferedMinY = info.minY - spec.bufferDistance;
            info.bufferedMaxY = info.maxY + spec.bufferDistance;

            tiles.push_back(info);
        }
    }
    return tiles;
}

double LargestCellOverhang(const std::vector<TileInfo>& tiles, double originX, double originY, double cellSize) {
    // an edge within a millionth of a cell of a grid line counts as on it
    constexpr double kOnGridLine = 1e-6;
    auto distancePastEdge = [&](double edge, double origin, bool isLowEdge) {
        double cells = (edge - origin) / cellSize;
        if (std::fabs(cells - std::round(cells)) <= kOnGridLine) return 0.0;
        return (isLowEdge ? cells - std::floor(cells) : std::ceil(cells) - cells) * cellSize;
    };
    double largest = 0.0;
    for (const auto& tile : tiles) {
        largest = (std::max)(largest, distancePastEdge(tile.minX, originX, true));
        largest = (std::max)(largest, distancePastEdge(tile.maxX, originX, false));
        largest = (std::max)(largest, distancePastEdge(tile.minY, originY, true));
        largest = (std::max)(largest, distancePastEdge(tile.maxY, originY, false));
    }
    return largest;
}

bool TileCellForPoint(double x, double y, const TileInfo& tile, const TileGridSpec& spec,
                      int cols, int rows, int& col, int& row) {
    //1. keep only points inside the tile's own area, not its buffer
    //  - left and top edges belong to this tile, right and bottom edges to
    //    the neighbour, except on the project's outer right/bottom edges
    bool onProjectRightEdge = tile.maxX >= spec.maxX;
    bool onProjectBottomEdge = tile.minY <= spec.minY;
    bool insideX = x >= tile.minX && (x < tile.maxX || (onProjectRightEdge && x == tile.maxX));
    bool insideY = y <= tile.maxY && (y > tile.minY || (onProjectBottomEdge && y == tile.minY));
    if (!insideX || !insideY) return false;

    //2. find the cell, rounding down (not toward zero)
    int colFound = static_cast<int>(std::floor((x - tile.minX) / spec.resolution));
    int rowFound = static_cast<int>(std::floor((tile.maxY - y) / spec.resolution));

    //3. a point exactly on the project's far right or bottom edge lands one
    //   cell past the last one -- pull it back into the last cell
    if (colFound >= cols) colFound = cols - 1;
    if (rowFound >= rows) rowFound = rows - 1;

    col = colFound;
    row = rowFound;
    return true;
}

bool ResolveProjectExtent(const std::vector<InputFileInfo>& inputFiles, const std::filesystem::path& inputDir,
                          bool hasExtent, double snapSize, TileGridSpec& spec, std::string& messageOut) {
    //1. combine header extents and count files overlapping spec
    size_t numFiles = inputFiles.size();
    size_t numInExtent = 0;
    double dataMinX = std::numeric_limits<double>::max();
    double dataMinY = std::numeric_limits<double>::max();
    double dataMaxX = std::numeric_limits<double>::lowest();
    double dataMaxY = std::numeric_limits<double>::lowest();
    for (const auto& f : inputFiles) {
        dataMinX = (std::min)(dataMinX, f.minX);
        dataMinY = (std::min)(dataMinY, f.minY);
        dataMaxX = (std::max)(dataMaxX, f.maxX);
        dataMaxY = (std::max)(dataMaxY, f.maxY);
        if (f.maxX >= spec.minX && f.minX <= spec.maxX && f.maxY >= spec.minY && f.minY <= spec.maxY) {
            ++numInExtent;
        }
    }

    //2. stop when there is nothing to process
    std::ostringstream msg;
    msg << std::fixed << std::setprecision(2);
    if (numFiles == 0) {
        msg << "no readable .las or .laz files found in " << inputDir.string();
        messageOut = msg.str();
        return false;
    }
    if (hasExtent) {
        if (numInExtent == 0) {
            msg << "none of the " << numFiles << " point files in " << inputDir.string()
                << " overlap /extent:" << spec.minX << "," << spec.minY << "," << spec.maxX << "," << spec.maxY
                << " -- the files cover " << dataMinX << "," << dataMinY << "," << dataMaxX << "," << dataMaxY;
            messageOut = msg.str();
            return false;
        }
        messageOut.clear();
        return true;
    }

    //3. no /extent: use the files' combined extent, snapped outward so cell
    //   edges fall on multiples of snapSize
    if (snapSize <= 0.0) snapSize = 1.0;
    spec.minX = std::floor(dataMinX / snapSize) * snapSize;
    spec.minY = std::floor(dataMinY / snapSize) * snapSize;
    spec.maxX = std::ceil(dataMaxX / snapSize) * snapSize;
    spec.maxY = std::ceil(dataMaxY / snapSize) * snapSize;
    msg << "No /extent given -- using the extent of the " << numFiles << " point files, snapped to "
        << snapSize << " units: " << spec.minX << "," << spec.minY << "," << spec.maxX << "," << spec.maxY;
    messageOut = msg.str();
    return true;
}

bool ResolveProjectExtent(const std::filesystem::path& inputDir, bool hasExtent, double snapSize,
                          TileGridSpec& spec, std::string& messageOut,
                          const fusion::lidar::Reprojection& reprojection) {
    // ScanInputFiles reads all headers in parallel in sorted order; inputDir
    // may also be a single LAS/LAZ file.
    std::vector<InputFileInfo> files = ScanInputFiles(inputDir, reprojection);
    return ResolveProjectExtent(files, inputDir, hasExtent, snapSize, spec, messageOut);
}

bool IsRasterFileExtension(std::string extension) {
    std::transform(extension.begin(), extension.end(), extension.begin(), ::tolower);
    return extension == ".tif" || extension == ".tiff" || extension == ".vrt" || extension == ".img" ||
           extension == ".asc" || extension == ".bil" || extension == ".dem" || extension == ".dtm";
}

bool DirectoryHoldsOnlyRasters(const std::filesystem::path& dirPath) {
    if (!std::filesystem::is_directory(dirPath)) return false;
    if (!fusion::lidar::ResolveInputFiles({dirPath.string()}).empty()) return false;
    for (const auto& entry : std::filesystem::directory_iterator(dirPath)) {
        if (entry.is_regular_file() && IsRasterFileExtension(entry.path().extension().string())) return true;
    }
    return false;
}

bool ResolveRasterProjectExtent(const fusion::raster::RasterInfo& rasterInfo, bool hasExtent, double snapSize,
                                TileGridSpec& spec, std::string& messageOut) {
    std::ostringstream msg;
    msg << std::fixed << std::setprecision(2);
    if (hasExtent) {
        bool isOutside = spec.maxX <= rasterInfo.minX || spec.minX >= rasterInfo.maxX ||
                         spec.maxY <= rasterInfo.minY || spec.minY >= rasterInfo.maxY;
        if (isOutside) {
            msg << "/extent does not overlap the input raster, which covers "
                << rasterInfo.minX << "," << rasterInfo.minY << "," << rasterInfo.maxX << "," << rasterInfo.maxY;
            messageOut = msg.str();
            return false;
        }
        messageOut.clear();
        return true;
    }
    if (snapSize <= 0.0) snapSize = 1.0;
    spec.minX = std::floor(rasterInfo.minX / snapSize) * snapSize;
    spec.minY = std::floor(rasterInfo.minY / snapSize) * snapSize;
    spec.maxX = std::ceil(rasterInfo.maxX / snapSize) * snapSize;
    spec.maxY = std::ceil(rasterInfo.maxY / snapSize) * snapSize;
    msg << "No /extent given -- using the extent of the input raster, snapped to "
        << snapSize << " units: " << spec.minX << "," << spec.minY << "," << spec.maxX << "," << spec.maxY;
    messageOut = msg.str();
    return true;
}

BatchPipeline::BatchPipeline(TileGridSpec gridSpec, PipelineJobOptions jobOptions)
    : m_gridSpec(gridSpec), m_options(jobOptions) {
    m_tiles = TileGridManager::GenerateTiles(m_gridSpec);
    std::filesystem::create_directories(m_options.outputDir);
}

void BatchPipeline::KeepTiles(const std::function<bool(const TileInfo& tile)>& isWanted) {
    m_tiles.erase(std::remove_if(m_tiles.begin(), m_tiles.end(), [&](const TileInfo& tile) { return !isWanted(tile); }),
                  m_tiles.end());
}

bool BatchPipeline::ExecutePipeline(const std::function<bool(const TileInfo& tile, const PipelineJobOptions& opts)>& tileTask,
                                    const std::function<bool(const TileInfo& tile)>& needsPoints,
                                    const std::function<bool()>& shouldStop) {
    std::cout << "[BatchPipeline] Starting batch processing for " << m_tiles.size()
              << " tiles with " << m_options.numThreads << " parallel workers...\n";

    std::atomic<size_t> completedTiles{0};
    size_t totalTiles = m_tiles.size();
    int workerCount = std::max(1, m_options.numThreads);

    // (tileID, path) so the table concatenation below can sort into a
    // stable, deterministic order regardless of which worker finishes a
    // given tile first -- completion order across threads is not tile
    // order, but a re-run's merged table must still come out identical.
    std::vector<std::pair<int, std::filesystem::path>> tileTablesByID;
    std::string tableExt = m_options.outputTablePath.extension().string();

    //1. group tiles into blocks of neighbours that share input files
    std::vector<InputFileInfo> inputFiles = m_options.hasInputFiles
        ? m_options.inputFiles
        : ScanInputFiles(m_options.inputPointCloudDir, m_options.reprojection, m_options.numThreads);
    std::vector<std::vector<TileInfo>> blocks = GroupTilesIntoBlocks(m_tiles, m_gridSpec, inputFiles);
    std::filesystem::path splitDir = m_options.splitDir.empty() ? (m_options.outputDir / "_tile_points") : m_options.splitDir;
    if (blocks.size() > 1) {
        std::cout << "[BatchPipeline] Running tiles in " << blocks.size() << " blocks; each input file shared by tiles in a block is read once per block.\n";
    }

    for (size_t b = 0; b < blocks.size(); ++b) {
        if (shouldStop && shouldStop()) break;
        std::vector<TileInfo>& blockTiles = blocks[b];

        //2. read each shared input file once, into one split file per tile
        std::vector<bool> tileNeedsPoints(blockTiles.size(), true);
        if (needsPoints) {
            for (size_t t = 0; t < blockTiles.size(); ++t) tileNeedsPoints[t] = needsPoints(blockTiles[t]);
        }
        //  - only the files near the block are passed on, so a project of many
        //    files and many tiles does not compare every file with every tile
        std::vector<InputFileInfo> blockFiles;
        {
            TileInfo blockArea = blockTiles.front();
            for (const auto& tile : blockTiles) {
                blockArea.bufferedMinX = (std::min)(blockArea.bufferedMinX, tile.bufferedMinX);
                blockArea.bufferedMinY = (std::min)(blockArea.bufferedMinY, tile.bufferedMinY);
                blockArea.bufferedMaxX = (std::max)(blockArea.bufferedMaxX, tile.bufferedMaxX);
                blockArea.bufferedMaxY = (std::max)(blockArea.bufferedMaxY, tile.bufferedMaxY);
            }
            for (const auto& file : inputFiles) {
                if (InputOverlapsTile(file, blockArea)) blockFiles.push_back(file);
            }
        }
        std::string splitError;
        if (!SplitInputsForTiles(blockTiles, blockFiles, tileNeedsPoints, splitDir, m_options.numThreads, splitError, m_options.reprojection)) {
            std::cerr << "Error: " << splitError << "\n";
        }

        //3. run the block's tiles on the worker threads
        std::atomic<size_t> currentIdx{0};
        size_t blockSize = blockTiles.size();
        std::vector<std::thread> workers;
        for (int w = 0; w < workerCount; ++w) {
            workers.emplace_back([this, &tileTask, &blockTiles, &currentIdx, &completedTiles, blockSize, totalTiles, &tileTablesByID, &tableExt, &shouldStop]() {
                while (!(shouldStop && shouldStop())) {
                    size_t idx = currentIdx.fetch_add(1);
                    if (idx >= blockSize) break;

                    const auto& tile = blockTiles[idx];
                    bool success = tileTask(tile, m_options);

                    if (success) {
                        std::lock_guard<std::mutex> lock(m_mutex);
                        std::filesystem::path tileRaster = m_options.outputDir / (tile.name + ".tif");
                        if (std::filesystem::exists(tileRaster)) {
                            m_tileRasterPaths.push_back(tileRaster);
                        }
                        if (!tableExt.empty()) {
                            std::filesystem::path tileTable = m_options.outputDir / (tile.name + tableExt);
                            if (std::filesystem::exists(tileTable)) {
                                tileTablesByID.emplace_back(tile.tileID, tileTable);
                            }
                        }
                    }

                    size_t comp = completedTiles.fetch_add(1) + 1;
                    std::cout << "[BatchPipeline] Progress: " << comp << "/" << totalTiles
                              << " (" << (comp * 100 / totalTiles) << "%) completed.\n";
                }
            });
        }

        for (auto& worker : workers) {
            if (worker.joinable()) worker.join();
        }

        //4. remove the block's split files before the next block writes its own
        RemoveSplitFiles(blockTiles);
    }
    {
        std::error_code ec;
        if (std::filesystem::is_directory(splitDir, ec) && std::filesystem::is_empty(splitDir, ec)) {
            std::filesystem::remove(splitDir, ec);
        }
    }

    std::cout << "[BatchPipeline] All tile tasks finished. Processed " << m_tileRasterPaths.size() << " rasters.\n";

    // Standardized Strategy A: Build VRT across tile rasters
    if (m_options.generateVRT && !m_tileRasterPaths.empty()) {
        m_vrtPath = m_options.outputDir / "project_gridmetrics.vrt";
        std::cout << "[BatchPipeline] Generating GDAL VRT at: " << m_vrtPath << "...\n";
        bool vrtOk = fusion::raster::GDALRaster::BuildVRT(m_vrtPath, m_tileRasterPaths);

        if (vrtOk) {
            std::cout << "[BatchPipeline] VRT successfully created.\n";
            if (m_options.mergeGeoTIFF) {
                std::filesystem::path mergedTif = m_options.outputDir / "project_gridmetrics_merged.tif";
                std::cout << "[BatchPipeline] Merging VRT to global GeoTIFF: " << mergedTif << "...\n";
                fusion::raster::GDALRaster::MergeVRTToGeoTIFF(m_vrtPath, mergedTif);
            }
        }
    }

    // Concatenate per-tile metrics tables into one project-level table, the
    // same "parallel per-tile write, single-threaded merge" shape as the
    // VRT mosaic above -- table rows are merged in ascending tile-ID order
    // so re-running produces byte-identical output regardless of worker
    // scheduling.
    if (!tableExt.empty() && !tileTablesByID.empty()) {
        std::sort(tileTablesByID.begin(), tileTablesByID.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        m_tileTablePaths.clear();
        for (const auto& [tileID, path] : tileTablesByID) {
            m_tileTablePaths.push_back(path);
        }

        m_mergedTablePath = m_options.outputTablePath;
        std::cout << "[BatchPipeline] Merging " << m_tileTablePaths.size() << " per-tile table(s) into: "
                  << m_mergedTablePath.string() << "...\n";
        if (!fusion::table::ConcatenateGridTables(m_mergedTablePath, m_tileTablePaths)) {
            std::cerr << "Error: failed to merge per-tile tables into '" << m_mergedTablePath.string() << "'.\n";
        }
    }

    return true;
}

} // namespace fusion::batch
