// gridmetrics.cpp : Comprehensive GridMetrics Executable for FUSION2
//
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/GridOriginOptions.h"
#include "fusion/cli/InputCheckOptions.h"
#include "fusion/cli/ParseUtil.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/raster/GDALRaster.h"
#include "fusion/raster/RasterFileWriter.h"
#include "fusion/raster/RasterPointReader.h"
#include "fusion/lidar/InputFileLog.h"
#include "fusion/lidar/InputResolver.h"
#include "fusion/lidar/MergedPointCloudReader.h"
#include "fusion/cli/CrsOptions.h"
#include "fusion/crs/LasCrs.h"
#include "fusion/lidar/LASPointCloud.h"
#include "fusion/lidar/PointFilter.h"
#include "fusion/batch/BatchPipeline.h"
#include "fusion/batch/TilePointSource.h"
#include "fusion/batch/StatusMessenger.h"
#include "fusion/metrics/ExperimentalMetrics.h"
#include "fusion/metrics/SurfaceStats.h"
#include "fusion/metrics/SentinelPolicy.h"
#include "fusion/metrics/PointCloudStats.h"
#include "fusion/metrics/HeightRounding.h"
#include "fusion/metrics/SpectralChannels.h"
#include "fusion/table/TableWriter.h"

#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <sstream>
#include <filesystem>
#include <cmath>
#include <functional>
#include <algorithm>
#include <numeric>
#include <map>
#include <iomanip>
#include <array>
#include <limits>
#include <memory>
#include <chrono>
#include <thread>
#include <atomic>
#include <exception>
#include <mutex>
#include <unordered_map>

#include "cpl_conv.h"

struct CellAccumulator {
    std::vector<float> elevations;
    std::vector<float> intensities;
    std::vector<fusion::metrics::Point3D> cellPoints;
    int totalReturns{0};
    int firstReturns{0};
    int returnsAboveGround{0};
    int returnsAboveMinHt{0};
    int returnsAboveHeightCut{0};
    // item 8: per-return-number counts (index 0..7 = return number 1..8,
    // index 8 = "9 or higher") and cover-variant support counts, all
    // computed directly from the unfiltered return set.
    std::array<int, 9> returnNumberCounts{};
    int returnsAboveMean{0};
    int returnsAboveMode{0};

    // /strata, /intstrata, and /rgb (spectral) per-point values, grouped
    // behind one lazily-allocated pointer instead of four always-present
    // containers (two vector<vector<float>>, two std::map<string,...>).
    // On a large grid (e.g. 5000x5000 = 25M cells) those four containers as
    // direct members add roughly 140 bytes/cell -- about 3.5 GB -- even
    // when a run uses none of /strata, /intstrata, or /rgb, and even for
    // cells that end up with zero points. Extras is only allocated for a
    // given cell the first time a point actually needs to record a value
    // in one of these four containers (see CellAccumulator::EnsureExtras
    // and the point loops in RunBatchTiledMode()/main()) -- so a run
    // without those options never allocates it at all, and a cell with no
    // points (or whose only points were filtered out before reaching the
    // strata/spectral bookkeeping) never allocates it either.
    struct Extras {
        // One bucket per /strata threshold, plus one "above the last
        // threshold" bucket (item 6: full per-stratum elevation values, not
        // just a count -- ComputePointStatBundle runs per non-empty bucket).
        std::vector<std::vector<float>> strataElevations;
        // One bucket per /intstrata threshold, plus one "above the last
        // threshold" bucket -- same shape as strataElevations above, but
        // holding each bucket's raw intensity values instead of elevation,
        // so ComputeStrataStatBundle can report stddev/min/max, not just a
        // mean.
        std::vector<std::vector<float>> strataIntensities;
        // /rgb: (item 7) -- one entry per selected, format-carried spectral
        // channel ("red","green","blue","nir"), populated in lockstep with
        // elevations/intensities (same elevation >= /minht gate).
        std::map<std::string, std::vector<float>> spectralValues;
        // /rgbstrata (new): per-channel spectral values bucketed by
        // elevation stratum -- keyed by channel prefix (a run may select
        // any subset), each holding one vector per /strata bucket,
        // populated unconditionally alongside strataElevations (not gated
        // by /minht).
        std::map<std::string, std::vector<std::vector<float>>> strataSpectralValues;
    };
    std::unique_ptr<Extras> extras;

    // Allocates extras on first use for this cell, sizing strataElevations/
    // strataIntensities to the requested bucket counts (0 buckets = that
    // stratification wasn't requested, so the corresponding vector stays
    // empty). A no-op if extras is already allocated -- numStrataBuckets/
    // numIntStrataBuckets are constant for the whole run, so re-sizing on a
    // later call would be redundant, never a correction.
    Extras& EnsureExtras(size_t numStrataBuckets, size_t numIntStrataBuckets) {
        if (!extras) {
            extras = std::make_unique<Extras>();
            if (numStrataBuckets > 0) {
                extras->strataElevations.resize(numStrataBuckets);
            }
            if (numIntStrataBuckets > 0) {
                extras->strataIntensities.resize(numIntStrataBuckets);
            }
        }
        return *extras;
    }
};

// Null-safe read helpers for CellAccumulator::Extras, used by every output
// loop below. A cell whose extras was never allocated (the /strata,
// /intstrata, or /rgb option wasn't in use, or no point that reached this
// cell needed it -- e.g. every point landing here was outlier-filtered
// before the strata bookkeeping step) is treated exactly like a cell whose
// bucket vector exists but is empty: both report zero points in that
// bucket, so output is identical either way.
static const std::vector<float>& StrataElevationBucket(const CellAccumulator& cell, size_t bucketIdx) {
    static const std::vector<float> kEmpty;
    if (!cell.extras || bucketIdx >= cell.extras->strataElevations.size()) {
        return kEmpty;
    }
    return cell.extras->strataElevations[bucketIdx];
}

static const std::vector<float>& StrataIntensityBucket(const CellAccumulator& cell, size_t bucketIdx) {
    static const std::vector<float> kEmpty;
    if (!cell.extras || bucketIdx >= cell.extras->strataIntensities.size()) {
        return kEmpty;
    }
    return cell.extras->strataIntensities[bucketIdx];
}

// Returns nullptr if this cell has no recorded spectral values for the
// given channel prefix at all (extras never allocated, or this channel
// never appeared for this cell).
static const std::vector<float>* SpectralValueBucket(const CellAccumulator& cell, const std::string& prefix) {
    if (!cell.extras) {
        return nullptr;
    }
    auto it = cell.extras->spectralValues.find(prefix);
    return (it != cell.extras->spectralValues.end()) ? &it->second : nullptr;
}

// Returns nullptr under the same conditions as SpectralValueBucket(), but
// for the per-stratum-bucket spectral values (one vector<float> per
// stratum bucket, for the given channel prefix).
static const std::vector<std::vector<float>>* StrataSpectralValueBuckets(const CellAccumulator& cell, const std::string& prefix) {
    if (!cell.extras) {
        return nullptr;
    }
    auto it = cell.extras->strataSpectralValues.find(prefix);
    return (it != cell.extras->strataSpectralValues.end()) ? &it->second : nullptr;
}

using fusion::cli::ParseFloatList;

// The four stat fields every per-stratum band set reports, in band order.
static const std::vector<std::string> kStrataSimpleStatNames = {"mean", "stddev", "min", "max"};

// /strataraster's per-stratum bands for one grid, in output band order;
// names[k] labels data[k]. Used by single-file and batch mode alike.
struct StrataRasterBands {
    std::vector<std::string> names;
    std::vector<std::vector<float>> data;
};

// Builds /strataraster's bands from the per-cell stratum buckets the point
// loop fills whenever /strata or /intstrata is given:
//  - per height stratum: a return-density band (same as densitymetrics'
//    own stratum bands), a count band, a proportion band, and
//    mean/stddev/min/max (count and proportion are already their own
//    bands, so StrataStatBundle's own copies aren't repeated)
//  - per intensity stratum: the same, minus the density band, since return
//    density belongs to the height bucketing, not to intensity
// A stratum with zero points in an otherwise non-empty cell gets
// noheightValue for its stat bands and a real 0 for its count/proportion
// (and density); a cell with no returns at all gets nodataValue throughout.
// Either bucket count may be 0, in which case that band group is skipped.
static StrataRasterBands BuildStrataRasterBands(const std::vector<CellAccumulator>& grid, size_t numStrataBuckets,
                                                size_t numIntStrataBuckets, double cellSize,
                                                float nodataValue, float noheightValue) {
    StrataRasterBands out;
    size_t numCells = grid.size();
    double cellArea = cellSize * cellSize;

    //1. adds one stratum's band set, from either the height or intensity buckets
    auto addStratum = [&](const std::string& prefix, bool withDensity, bool fromIntensity, size_t s,
                          const std::string& densityName) {
        size_t firstBand = out.data.size();
        size_t numBands = (withDensity ? 1 : 0) + 2 + kStrataSimpleStatNames.size();
        if (withDensity) out.names.push_back(densityName);
        out.names.push_back(prefix + "count");
        out.names.push_back(prefix + "proportion");
        for (const auto& stat : kStrataSimpleStatNames) out.names.push_back(prefix + stat);
        out.data.resize(firstBand + numBands, std::vector<float>(numCells, nodataValue));

        for (size_t i = 0; i < numCells; ++i) {
            const auto& cell = grid[i];
            if (cell.totalReturns == 0) continue;
            const std::vector<float>& bucket = fromIntensity ? StrataIntensityBucket(cell, s) : StrataElevationBucket(cell, s);
            std::vector<double> bucketD(bucket.begin(), bucket.end());
            fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucketD, cell.totalReturns);
            size_t band = firstBand;
            if (withDensity) out.data[band++][i] = static_cast<float>(b.count / cellArea);
            out.data[band++][i] = static_cast<float>(b.count);
            out.data[band++][i] = static_cast<float>(b.proportion);
            float stats[4] = {static_cast<float>(b.mean), static_cast<float>(b.stddev),
                              static_cast<float>(b.min), static_cast<float>(b.max)};
            for (size_t k = 0; k < kStrataSimpleStatNames.size(); ++k) {
                out.data[band++][i] = (b.count > 0) ? stats[k] : noheightValue;
            }
        }
    };

    //2. height strata, then intensity strata
    for (size_t s = 0; s < numStrataBuckets; ++s) {
        std::ostringstream label;
        label << std::setw(2) << std::setfill('0') << s;
        addStratum("stratum_" + label.str() + "_", true, false, s, "density_stratum_" + label.str());
    }
    for (size_t s = 0; s < numIntStrataBuckets; ++s) {
        std::ostringstream label;
        label << std::setw(2) << std::setfill('0') << s;
        addStratum("intstratum_" + label.str() + "_", false, true, s, "");
    }
    return out;
}

// Finds the ground raster for a run, in either mode: /ground if given,
// otherwise the second positional argument, as in the usage line's
// "[optional raster ground path]" -- but only when that argument is not
// itself a LAS/LAZ file or a folder of them, since single-file mode also
// accepts several point files as positional arguments. Returns an empty
// string when no ground raster was given.
static std::string ResolveGroundPath(const fusion::cli::ArgumentParser& parser, const std::vector<std::string>& posArgs) {
    if (auto g = parser.GetOption("ground")) return *g;
    if (posArgs.size() > 1 && std::filesystem::exists(posArgs[1]) &&
        fusion::lidar::ResolveInputFiles({posArgs[1]}).empty()) {
        return posArgs[1];
    }
    return "";
}

using fusion::batch::IsRasterFileExtension;
using fusion::batch::DirectoryHoldsOnlyRasters;

// Raster input for tiled mode: calls onPixel once for every pixel of the
// raster whose center lies inside the tile's own area (not its buffer),
// as a first return at the pixel center with the pixel value as its
// elevation, so the tile task bins pixels exactly as it bins points. Rows
// are read in blocks to bound memory. A missing-data pixel is skipped, or,
// with nodataAsZero, passed as a zero-height return flagged with
// PointRecord::synthetic so the caller does not subtract ground from it.
// Returns false when the raster cannot be opened or read.
static bool ForEachTilePixel(const std::string& rasterPath, const fusion::batch::TileInfo& tile,
                             bool nodataAsZero,
                             const std::function<void(const fusion::lidar::PointRecord&)>& onPixel) {
    // 1. open the raster and limit reading to the pixels whose centers are in the tile
    fusion::raster::RasterPointReader pixelReader;
    if (!pixelReader.Open(rasterPath, nodataAsZero)) return false;
    pixelReader.SetWindow(tile.minX, tile.minY, tile.maxX, tile.maxY);

    // 2. hand each pixel on
    fusion::lidar::PointRecord pixel;
    while (pixelReader.ReadNextPoint(pixel)) {
        onPixel(pixel);
    }
    return !pixelReader.HadReadError();
}

// One raster of a raster input that is read pixel by pixel with its pixel
// centers converted to the run's CRS (see ForEachTilePixelConverted).
struct RasterSource {
    std::string path;
    fusion::raster::RasterInfo info;

    // From the raster's CRS to the run's CRS, and back; both null when the
    // raster is already in the run's CRS and height unit.
    const fusion::crs::CoordTransform* toTarget{nullptr};
    const fusion::crs::CoordTransform* fromTarget{nullptr};
};

// Like ForEachTilePixel, for rasters that may be in other CRSs than the run.
// A raster in another CRS is read over the part of it that holds the tile
// (the tile's box converted to the raster's CRS, with a pixel of margin), each
// pixel center is converted to the run's CRS and its height by the height
// unit factor, and the pixel is passed on only when the converted center lies
// in the tile (lower edges included, upper edges excluded, so a pixel on a
// seam goes to one tile). A pixel that cannot be converted is skipped.
// Returns false when a raster cannot be opened or read.
static bool ForEachTilePixelConverted(const std::vector<RasterSource>& sources, const fusion::batch::TileInfo& tile,
                                      bool nodataAsZero,
                                      const std::function<void(const fusion::lidar::PointRecord&)>& onPixel) {
    for (size_t source_i = 0; source_i < sources.size(); ++source_i) {
        const RasterSource& source = sources[source_i];

        // 1. the window to read, in the raster's own coordinates
        double windowMinX = tile.minX;
        double windowMinY = tile.minY;
        double windowMaxX = tile.maxX;
        double windowMaxY = tile.maxY;
        if (source.fromTarget != nullptr) {
            bool is_extent_converted = source.fromTarget->TransformExtent(
                tile.minX, tile.minY, tile.maxX, tile.maxY, windowMinX, windowMinY, windowMaxX, windowMaxY);
            if (!is_extent_converted) {
                continue;
            }
            double marginX = std::abs(source.info.pixelWidth);
            double marginY = std::abs(source.info.pixelHeight);
            windowMinX -= marginX;
            windowMaxX += marginX;
            windowMinY -= marginY;
            windowMaxY += marginY;
        }

        // 2. skip a raster that does not reach the window
        bool is_outside = windowMaxX < source.info.minX || windowMinX > source.info.maxX ||
                          windowMaxY < source.info.minY || windowMinY > source.info.maxY;
        if (is_outside) {
            continue;
        }

        // 3. read the window
        fusion::raster::RasterPointReader pixelReader;
        if (!pixelReader.Open(source.path, nodataAsZero)) {
            return false;
        }
        pixelReader.SetWindow(windowMinX, windowMinY, windowMaxX, windowMaxY);

        // 4. convert each pixel and hand it on
        fusion::lidar::PointRecord pixel;
        while (pixelReader.ReadNextPoint(pixel)) {
            if (source.toTarget != nullptr) {
                size_t n_failed = source.toTarget->Transform(&pixel.x, &pixel.y, &pixel.z, 1, sizeof(double));
                if (n_failed > 0 || !std::isfinite(pixel.x) || !std::isfinite(pixel.y)) {
                    continue;
                }
                bool is_in_tile = pixel.x >= tile.minX && pixel.x < tile.maxX &&
                                  pixel.y >= tile.minY && pixel.y < tile.maxY;
                if (!is_in_tile) {
                    continue;
                }
            }
            onPixel(pixel);
        }
        if (pixelReader.HadReadError()) {
            return false;
        }
    }
    return true;
}

// Writes one GeoTIFF holding the given bands (each with a name and its
// values), under a temporary name until it is complete, and prints what went
// wrong when it cannot. BandDefList is a vector of a function's own struct
// with members `name` and `data`.
template <typename BandDefList>
static bool WriteBandsToRaster(const std::filesystem::path& path, int cols, int rows, const BandDefList& bandDefs,
                               const std::string& projectionWKT, const double* geotransform, double noDataValue,
                               bool isCog) {
    fusion::raster::RasterFileSpec spec;
    spec.cols = cols;
    spec.rows = rows;
    spec.projectionWKT = projectionWKT;
    std::copy(geotransform, geotransform + 6, spec.geotransform);
    spec.noDataValue = noDataValue;
    spec.isCog = isCog;
    for (const auto& bandDef : bandDefs) {
        spec.bandNames.push_back(bandDef.name);
    }
    std::string error;
    bool isWritten = fusion::raster::WriteRasterFile(
        path, spec, [&](size_t b) -> const std::vector<float>& { return bandDefs[b].data; }, error);
    if (!isWritten) {
        std::cerr << "Error: " + error + "\n";
    }
    return isWritten;
}

// Appends all accumulated point values and counts from src into dst.
// Used when two or more input files contribute points to the same grid cell.
static void MergeCellAccumulator(CellAccumulator& dst, CellAccumulator&& src,
                                 size_t numStrataBuckets, size_t numIntStrataBuckets) {
    if (src.totalReturns == 0) return;

    // 1. merge scalar counts
    dst.totalReturns += src.totalReturns;
    dst.firstReturns += src.firstReturns;
    dst.returnsAboveGround += src.returnsAboveGround;
    dst.returnsAboveMinHt += src.returnsAboveMinHt;
    dst.returnsAboveHeightCut += src.returnsAboveHeightCut;
    dst.returnsAboveMean += src.returnsAboveMean;
    dst.returnsAboveMode += src.returnsAboveMode;
    for (size_t k = 0; k < dst.returnNumberCounts.size(); ++k) {
        dst.returnNumberCounts[k] += src.returnNumberCounts[k];
    }

    // 2. merge per-point vectors (move directly when dst is still empty)
    auto appendVec = [](auto& to, auto&& from) {
        if (from.empty()) return;
        if (to.empty()) {
            to = std::move(from);
        } else {
            to.insert(to.end(), from.begin(), from.end());
        }
    };
    appendVec(dst.elevations, std::move(src.elevations));
    appendVec(dst.intensities, std::move(src.intensities));
    appendVec(dst.cellPoints, std::move(src.cellPoints));

    // 3. merge optional strata and spectral containers
    if (!src.extras) return;
    if (!dst.extras) {
        dst.extras = std::move(src.extras);
        return;
    }

    auto& dstEx = dst.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
    auto& srcEx = *src.extras;
    for (size_t s = 0; s < srcEx.strataElevations.size() && s < dstEx.strataElevations.size(); ++s) {
        appendVec(dstEx.strataElevations[s], std::move(srcEx.strataElevations[s]));
    }
    for (size_t s = 0; s < srcEx.strataIntensities.size() && s < dstEx.strataIntensities.size(); ++s) {
        appendVec(dstEx.strataIntensities[s], std::move(srcEx.strataIntensities[s]));
    }
    for (auto& [prefix, vals] : srcEx.spectralValues) {
        appendVec(dstEx.spectralValues[prefix], std::move(vals));
    }
    for (auto& [prefix, buckets] : srcEx.strataSpectralValues) {
        auto& dstBuckets = dstEx.strataSpectralValues[prefix];
        if (dstBuckets.size() < buckets.size()) {
            dstBuckets.resize(buckets.size());
        }
        for (size_t s = 0; s < buckets.size(); ++s) {
            appendVec(dstBuckets[s], std::move(buckets[s]));
        }
    }
}

// Finds the global grid cell (col, row) for point (x, y), matching
// TileCellForPoint's edge conventions: points on the project's outer right
// or bottom edges clamp into the last column or row.
static bool GlobalCellForPoint(double x, double y, const fusion::batch::TileGridSpec& spec,
                               int cols, int rows, int& col, int& row) {
    if (x < spec.minX || x > spec.maxX || y < spec.minY || y > spec.maxY) {
        return false;
    }
    int colFound = static_cast<int>(std::floor((x - spec.minX) / spec.resolution));
    int rowFound = static_cast<int>(std::floor((spec.maxY - y) / spec.resolution));
    if (colFound < 0 || rowFound < 0) {
        return false;
    }
    if (colFound >= cols) colFound = cols - 1;
    if (rowFound >= rows) rowFound = rows - 1;
    col = colFound;
    row = rowFound;
    return true;
}

// File-driven parallel mode for point-cloud directories: each worker thread
// reads one LAS/LAZ file once into a private grid sized to that file's cells.
// Cells covered by a single file are computed immediately with no locks; cells
// covered by multiple files are merged in deterministic file-index order and
// computed as soon as their last covering file finishes.
// Returns 0 on success, 1 on error, or -1 if the global output grid exceeds
// the 32 GB memory cap (signaling the caller to fall back to BatchPipeline).
static int RunBatchFileParallelMode(fusion::cli::ArgumentParser& parser,
                                    const std::filesystem::path& inputDir,
                                    const std::filesystem::path& outDir,
                                    const fusion::batch::TileGridSpec& gridSpec,
                                    const fusion::batch::PipelineJobOptions& opts,
                                    const fusion::lidar::PointFilter& pointFilter,
                                    const fusion::metrics::HeightRounding& heightRounding,
                                    const fusion::cli::CrsOptions::GroundConversion& groundConversion,
                                    const std::string& commandLine) {
    auto tTotal0 = std::chrono::steady_clock::now();
    bool enableProfile = parser.HasFlag("profile");
    bool explicitTileSize = parser.WasExplicit("tilesize");
    double res = gridSpec.resolution;

    int globalCols = static_cast<int>(std::ceil((gridSpec.maxX - gridSpec.minX) / res));
    int globalRows = static_cast<int>(std::ceil((gridSpec.maxY - gridSpec.minY) / res));
    if (globalCols <= 0) globalCols = 1;
    if (globalRows <= 0) globalRows = 1;
    size_t numCells = static_cast<size_t>(globalCols) * static_cast<size_t>(globalRows);

    // 1. parse metric options and compute output band count for the 32 GB cap
    double outlierMin = -99999.0, outlierMax = 99999.0;
    bool hasOutlier = false;
    if (!opts.outlier.empty()) {
        auto vals = ParseFloatList(opts.outlier);
        if (vals.size() >= 2) {
            outlierMin = vals[0];
            outlierMax = vals[1];
            hasOutlier = true;
        }
    }

    fusion::metrics::SpectralChannelSelection spectralSelection;
    if (!opts.rgb.empty()) {
        spectralSelection = opts.spectralUnionResolved
            ? fusion::metrics::ParseSpectralChannelsForFlags(opts.rgb, opts.anyFileHasRGB, opts.anyFileHasNIR)
            : fusion::metrics::ParseSpectralChannels(opts.rgb, opts.pointFormat);
    }

    std::vector<double> strata = !opts.strata.empty() ? ParseFloatList(opts.strata) : std::vector<double>{};
    std::vector<double> intStrata = !opts.intStrata.empty() ? ParseFloatList(opts.intStrata) : strata;
    size_t numStrataBuckets = strata.empty() ? 0 : strata.size() + 1;
    size_t numIntStrataBuckets = (intStrata.empty() || opts.noIntensity) ? 0 : intStrata.size() + 1;
    bool wantTable = !opts.outputTablePath.empty();
    bool needHeightStrataSummary = (opts.enableStrataRaster || wantTable) && (numStrataBuckets > 0);
    bool needIntStrataSummary = (opts.enableStrataRaster || wantTable) && (numIntStrataBuckets > 0);
    bool needRgbStrataSummary = opts.enableRgbStrata && wantTable && (numStrataBuckets > 0) && !spectralSelection.channels.empty();

    std::vector<std::string> elevColNames = fusion::metrics::PointStatBundleColumnNames("ht_");
    std::vector<std::string> intColNames = fusion::metrics::PointStatBundleColumnNames("int_");
    std::vector<std::string> expNames = opts.enableExp ? fusion::metrics::GetExperimentalMetricsNames() : std::vector<std::string>{};

    size_t totalFloatBands = elevColNames.size() + 1 + 2 + 9 + 6; // ht_*, profile_area, cover, density, r1..r9, 6 cover variants
    if (!opts.noIntensity) totalFloatBands += intColNames.size();
    totalFloatBands += spectralSelection.channels.size() * elevColNames.size();
    if (opts.enableSurfStats) totalFloatBands += 4; // surfSourceMax/Mean + areaRatio/roughness
    if (needHeightStrataSummary) totalFloatBands += numStrataBuckets * (opts.enableStrataRaster ? 7 : 6);
    if (needIntStrataSummary) totalFloatBands += numIntStrataBuckets * 6;
    if (needRgbStrataSummary) totalFloatBands += spectralSelection.channels.size() * numStrataBuckets * 4;
    if (opts.enableExp) totalFloatBands += expNames.size();
    if (wantTable) totalFloatBands += 2; // totalReturns + firstReturns

    double maxMemGB = 32.0;
    if (auto mm = parser.GetOption("maxmem")) {
        try {
            maxMemGB = std::stod(*mm);
        } catch (const std::exception&) {
            std::cerr << "Error: /maxmem must be a non-negative number in GB (0 for unlimited).\n";
            return 1;
        }
        if (maxMemGB < 0.0 || !std::isfinite(maxMemGB)) {
            std::cerr << "Error: /maxmem must be a non-negative number in GB (0 for unlimited).\n";
            return 1;
        }
    }

    uint64_t estimatedBandBytes = static_cast<uint64_t>(numCells) * static_cast<uint64_t>(totalFloatBands) * sizeof(float);
    double estimatedGB = static_cast<double>(estimatedBandBytes) / (1024.0 * 1024.0 * 1024.0);
    if (maxMemGB > 0.0 && estimatedGB > maxMemGB) {
        std::cout << "[GridMetrics] Global output grid (" << globalCols << "x" << globalRows << " cells, "
                  << totalFloatBands << " bands, ~" << std::fixed << std::setprecision(2) << estimatedGB
                  << " GB) exceeds /maxmem:" << std::setprecision(2) << maxMemGB
                  << " GB limit -- falling back to tiled batch mode (raise with /maxmem:<GB> or /maxmem:0).\n";
        return -1;
    }

    // 2. scan input files, filter to project extent, and compute each file's padded cell box
    std::vector<fusion::batch::InputFileInfo> allFiles = opts.hasInputFiles
        ? opts.inputFiles
        : fusion::batch::ScanInputFiles(inputDir, opts.reprojection, opts.numThreads);
    struct ActiveFile {
        size_t fileIndex{0}; // original ScanInputFiles order, for deterministic overlap merging
        fusion::batch::InputFileInfo info;
        int c0{0}, c1{0}, r0{0}, r1{0};
        double centerX{0.0}, centerY{0.0};
    };
    std::vector<ActiveFile> workQueue;
    double sumFileHeight = 0.0;
    for (size_t fi = 0; fi < allFiles.size(); ++fi) {
        const auto& f = allFiles[fi];
        if (f.maxX < gridSpec.minX || f.minX > gridSpec.maxX ||
            f.maxY < gridSpec.minY || f.minY > gridSpec.maxY) {
            continue;
        }
        double clampedMinX = (std::max)(f.minX, gridSpec.minX);
        double clampedMaxX = (std::min)(f.maxX, gridSpec.maxX);
        double clampedMinY = (std::max)(f.minY, gridSpec.minY);
        double clampedMaxY = (std::min)(f.maxY, gridSpec.maxY);

        // Pad by 1 cell on every side so points sitting on a file's right/bottom
        // edge (or shifted by floating-point rounding) always land inside the
        // file's declared cell box.
        int c0 = (std::max)(0, static_cast<int>(std::floor((clampedMinX - gridSpec.minX) / res)) - 1);
        int c1 = (std::min)(globalCols - 1, static_cast<int>(std::floor((clampedMaxX - gridSpec.minX) / res)) + 1);
        int r0 = (std::max)(0, static_cast<int>(std::floor((gridSpec.maxY - clampedMaxY) / res)) - 1);
        int r1 = (std::min)(globalRows - 1, static_cast<int>(std::floor((gridSpec.maxY - clampedMinY) / res)) + 1);

        ActiveFile af;
        af.fileIndex = fi;
        af.info = f;
        af.c0 = c0;
        af.c1 = c1;
        af.r0 = r0;
        af.r1 = r1;
        af.centerX = 0.5 * (f.minX + f.maxX);
        af.centerY = 0.5 * (f.minY + f.maxY);
        sumFileHeight += (std::max)(res, f.maxY - f.minY);
        workQueue.push_back(std::move(af));
    }

    if (workQueue.empty()) {
        std::cerr << "Error: no input LAS/LAZ files overlap the project extent.\n";
        return 1;
    }

    // 3. count how many files cover each cell, and sort files spatially so
    //    neighboring files finish close together (keeping overlap memory small)
    std::vector<uint32_t> coveringFileCount(numCells, 0);
    for (const auto& af : workQueue) {
        for (int r = af.r0; r <= af.r1; ++r) {
            size_t rowOff = static_cast<size_t>(r) * static_cast<size_t>(globalCols);
            for (int c = af.c0; c <= af.c1; ++c) {
                coveringFileCount[rowOff + static_cast<size_t>(c)]++;
            }
        }
    }

    double avgFileHeight = sumFileHeight / static_cast<double>(workQueue.size());
    if (avgFileHeight <= 0.0) avgFileHeight = res;
    std::sort(workQueue.begin(), workQueue.end(), [avgFileHeight](const ActiveFile& a, const ActiveFile& b) {
        long long bandA = static_cast<long long>(std::floor(a.centerY / avgFileHeight));
        long long bandB = static_cast<long long>(std::floor(b.centerY / avgFileHeight));
        if (bandA != bandB) return bandA > bandB; // north to south
        if (a.centerX != b.centerX) return a.centerX < b.centerX; // west to east
        return a.fileIndex < b.fileIndex;
    });

    // 4. open and cache the ground raster once on the main thread so every
    //    worker samples it read-only with no lock contention
    fusion::raster::GDALRaster groundRaster;
    bool hasGround = false;
    if (!opts.groundPath.empty()) {
        if (!groundRaster.Open(opts.groundPath)) {
            std::cerr << "Error: could not open ground raster '" << opts.groundPath << "'.\n";
            return 1;
        }

        // the part of the ground raster under the grid, in the raster's own
        // coordinates when the points are in another CRS
        double windowMinX = gridSpec.minX - res;
        double windowMinY = gridSpec.minY - res;
        double windowMaxX = gridSpec.maxX + res;
        double windowMaxY = gridSpec.maxY + res;
        if (groundConversion.IsActive()) {
            double convertedMinX = 0.0, convertedMinY = 0.0, convertedMaxX = 0.0, convertedMaxY = 0.0;
            bool is_extent_converted = groundConversion.pointsToGround->TransformExtent(
                windowMinX, windowMinY, windowMaxX, windowMaxY
                , convertedMinX, convertedMinY, convertedMaxX, convertedMaxY);
            if (!is_extent_converted) {
                std::cerr << "Error: the grid extent could not be converted to the ground raster's CRS.\n";
                return 1;
            }
            double groundMargin = std::abs(groundRaster.GetInfo().pixelWidth) * 2.0;
            windowMinX = convertedMinX - groundMargin;
            windowMinY = convertedMinY - groundMargin;
            windowMaxX = convertedMaxX + groundMargin;
            windowMaxY = convertedMaxY + groundMargin;
        }
        groundRaster.SetCacheWindowForExtent(windowMinX, windowMinY, windowMaxX, windowMaxY);
        // Populate the band cache on the main thread before spawning workers
        groundRaster.GetCachedBandData(1);
        hasGround = true;
    }
    fusion::raster::BilinearSampler groundSampler(groundRaster);
    if (groundConversion.IsActive()) {
        groundSampler.SetPointConversion(groundConversion.pointsToGround, groundConversion.valueFactor);
    }

    // 5. allocate global output band arrays (initialized to /nodata)
    float ND = opts.nodataValue;
    float NH = opts.noheightValue;
    double cellArea = res * res;

    std::vector<std::vector<float>> elevBands(elevColNames.size(), std::vector<float>(numCells, ND));
    std::vector<std::vector<float>> intBands(opts.noIntensity ? 0 : intColNames.size(), std::vector<float>(numCells, ND));
    std::vector<float> elevProfileArea(numCells, ND);

    constexpr float kSurfNoValue = -3.0e38f;
    std::vector<float> surfSourceMax(opts.enableSurfStats ? numCells : 0, kSurfNoValue);
    std::vector<float> surfSourceMean(opts.enableSurfStats ? numCells : 0, kSurfNoValue);

    std::vector<float> bandCover(numCells, ND), bandDensity(numCells, ND);
    std::vector<std::vector<float>> returnNumberBands(9, std::vector<float>(numCells, ND));
    std::vector<float> bandAllCover(numCells, ND), bandAfCover(numCells, ND);
    std::vector<float> bandAllAboveMean(numCells, ND), bandAllAboveMode(numCells, ND);
    std::vector<float> bandAfAboveMean(numCells, ND), bandAfAboveMode(numCells, ND);

    std::vector<std::string> spectralChannelPrefixes;
    std::map<std::string, std::vector<std::string>> spectralColNames;
    std::map<std::string, std::vector<std::vector<float>>> spectralBands;
    for (const auto& spec : spectralSelection.channels) {
        spectralChannelPrefixes.push_back(spec.prefix);
        auto colNames = fusion::metrics::PointStatBundleColumnNames(spec.prefix + "_");
        spectralBands[spec.prefix] = std::vector<std::vector<float>>(colNames.size(), std::vector<float>(numCells, ND));
        spectralColNames[spec.prefix] = std::move(colNames);
    }

    // Per-stratum summary bands computed on the fly as each cell finishes, so
    // CellAccumulator::extras can be freed immediately instead of kept in RAM.
    // Layout per height stratum (stride 7 when enableStrataRaster, else 6):
    //   [density (if enableStrataRaster)], count, proportion, mean, stddev, min, max
    // Layout per intensity stratum (stride 6):
    //   count, proportion, mean, stddev, min, max
    size_t heightStrataStride = opts.enableStrataRaster ? 7 : 6;
    std::vector<std::string> heightStrataBandNames;
    std::vector<std::vector<float>> heightStrataBands;
    if (needHeightStrataSummary) {
        heightStrataBands.resize(numStrataBuckets * heightStrataStride, std::vector<float>(numCells, ND));
        for (size_t s = 0; s < numStrataBuckets; ++s) {
            std::ostringstream label;
            label << std::setw(2) << std::setfill('0') << s;
            std::string prefix = "stratum_" + label.str() + "_";
            if (opts.enableStrataRaster) {
                heightStrataBandNames.push_back("density_stratum_" + label.str());
            }
            heightStrataBandNames.push_back(prefix + "count");
            heightStrataBandNames.push_back(prefix + "proportion");
            for (const auto& stat : kStrataSimpleStatNames) {
                heightStrataBandNames.push_back(prefix + stat);
            }
        }
    }

    std::vector<std::string> intStrataBandNames;
    std::vector<std::vector<float>> intStrataBands;
    if (needIntStrataSummary) {
        intStrataBands.resize(numIntStrataBuckets * 6, std::vector<float>(numCells, ND));
        for (size_t s = 0; s < numIntStrataBuckets; ++s) {
            std::ostringstream label;
            label << std::setw(2) << std::setfill('0') << s;
            std::string prefix = "intstratum_" + label.str() + "_";
            intStrataBandNames.push_back(prefix + "count");
            intStrataBandNames.push_back(prefix + "proportion");
            for (const auto& stat : kStrataSimpleStatNames) {
                intStrataBandNames.push_back(prefix + stat);
            }
        }
    }

    std::map<std::string, std::vector<std::vector<float>>> rgbStrataBands;
    if (needRgbStrataSummary) {
        for (const auto& prefix : spectralChannelPrefixes) {
            rgbStrataBands[prefix] = std::vector<std::vector<float>>(
                numStrataBuckets * kStrataSimpleStatNames.size(), std::vector<float>(numCells, ND));
        }
    }

    std::map<std::string, std::vector<float>> expBands;
    if (opts.enableExp) {
        for (const auto& name : expNames) {
            expBands[name] = std::vector<float>(numCells, ND);
        }
    }

    std::vector<int> cellTotalReturns(wantTable ? numCells : 0, 0);
    std::vector<int> cellFirstReturns(wantTable ? numCells : 0, 0);

    // 6. per-cell metric computation helper (lock-free: each globalIdx is
    //    computed exactly once after all covering files have contributed)
    auto computeCellMetrics = [&](size_t i, CellAccumulator& cell) {
        if (cell.totalReturns == 0) return;

        if (wantTable) {
            cellTotalReturns[i] = cell.totalReturns;
            cellFirstReturns[i] = cell.firstReturns;
        }

        if (!cell.elevations.empty()) {
            fusion::metrics::PointStatBundle bundle;
            if (heightRounding.isEnabled) {
                fusion::metrics::SortRoundedHeights(cell.elevations, heightRounding.multiplier);
                bundle = fusion::metrics::ComputePointStatBundleFromSorted(cell.elevations);
            } else {
                bundle = fusion::metrics::ComputePointStatBundle(cell.elevations);
            }
            std::vector<float> vals = fusion::metrics::PointStatBundleAsVector(bundle);
            for (size_t k = 0; k < vals.size(); ++k) elevBands[k][i] = vals[k];
            elevProfileArea[i] = fusion::metrics::ComputeProfileArea(bundle);
            if (opts.enableSurfStats) {
                surfSourceMax[i] = bundle.max;
                surfSourceMean[i] = bundle.mean;
            }
            for (float v : cell.elevations) {
                if (v > bundle.mean) cell.returnsAboveMean++;
                if (v > bundle.mode) cell.returnsAboveMode++;
            }
        } else {
            for (auto& band : elevBands) band[i] = NH;
            elevProfileArea[i] = NH;
        }

        int denom = opts.firstOnly ? cell.firstReturns : cell.totalReturns;
        if (denom > 0) {
            bandCover[i] = static_cast<float>(100.0 * cell.returnsAboveHeightCut / denom);
        }
        bandDensity[i] = static_cast<float>(cell.totalReturns / cellArea);

        for (size_t rn = 0; rn < returnNumberBands.size(); ++rn) {
            returnNumberBands[rn][i] = static_cast<float>(cell.returnNumberCounts[rn]);
        }
        bandAllCover[i] = static_cast<float>(100.0 * cell.returnsAboveHeightCut / cell.totalReturns);
        if (cell.firstReturns > 0) {
            bandAfCover[i] = static_cast<float>(100.0 * cell.returnsAboveHeightCut / cell.firstReturns);
        }
        bandAllAboveMean[i] = static_cast<float>(100.0 * cell.returnsAboveMean / cell.totalReturns);
        bandAllAboveMode[i] = static_cast<float>(100.0 * cell.returnsAboveMode / cell.totalReturns);
        if (cell.firstReturns > 0) {
            bandAfAboveMean[i] = static_cast<float>(100.0 * cell.returnsAboveMean / cell.firstReturns);
            bandAfAboveMode[i] = static_cast<float>(100.0 * cell.returnsAboveMode / cell.firstReturns);
        }

        if (!opts.noIntensity) {
            if (!cell.intensities.empty()) {
                fusion::metrics::PointStatBundle intBundle = fusion::metrics::ComputePointStatBundle(cell.intensities);
                std::vector<float> intVals = fusion::metrics::PointStatBundleAsVector(intBundle);
                for (size_t k = 0; k < intVals.size(); ++k) intBands[k][i] = intVals[k];
            } else {
                for (auto& band : intBands) band[i] = NH;
            }
        }

        for (const auto& prefix : spectralChannelPrefixes) {
            const std::vector<float>* vals_ptr = SpectralValueBucket(cell, prefix);
            auto& bands = spectralBands.at(prefix);
            if (vals_ptr && !vals_ptr->empty()) {
                fusion::metrics::PointStatBundle bundle = fusion::metrics::ComputePointStatBundle(*vals_ptr);
                std::vector<float> vals = fusion::metrics::PointStatBundleAsVector(bundle);
                for (size_t k = 0; k < vals.size(); ++k) bands[k][i] = vals[k];
            } else {
                for (auto& band : bands) band[i] = NH;
            }
        }

        if (needHeightStrataSummary) {
            for (size_t s = 0; s < numStrataBuckets; ++s) {
                const std::vector<float>& bucket = StrataElevationBucket(cell, s);
                std::vector<double> bucketD(bucket.begin(), bucket.end());
                fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucketD, cell.totalReturns);
                size_t band = s * heightStrataStride;
                if (opts.enableStrataRaster) {
                    heightStrataBands[band++][i] = static_cast<float>(b.count / cellArea);
                }
                heightStrataBands[band++][i] = static_cast<float>(b.count);
                heightStrataBands[band++][i] = static_cast<float>(b.proportion);
                if (b.count > 0) {
                    heightStrataBands[band++][i] = static_cast<float>(b.mean);
                    heightStrataBands[band++][i] = static_cast<float>(b.stddev);
                    heightStrataBands[band++][i] = static_cast<float>(b.min);
                    heightStrataBands[band++][i] = static_cast<float>(b.max);
                } else {
                    for (size_t k = 0; k < 4; ++k) heightStrataBands[band++][i] = NH;
                }
            }
        }

        if (needIntStrataSummary) {
            for (size_t s = 0; s < numIntStrataBuckets; ++s) {
                const std::vector<float>& bucket = StrataIntensityBucket(cell, s);
                std::vector<double> bucketD(bucket.begin(), bucket.end());
                fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucketD, cell.totalReturns);
                size_t band = s * 6;
                intStrataBands[band++][i] = static_cast<float>(b.count);
                intStrataBands[band++][i] = static_cast<float>(b.proportion);
                if (b.count > 0) {
                    intStrataBands[band++][i] = static_cast<float>(b.mean);
                    intStrataBands[band++][i] = static_cast<float>(b.stddev);
                    intStrataBands[band++][i] = static_cast<float>(b.min);
                    intStrataBands[band++][i] = static_cast<float>(b.max);
                } else {
                    for (size_t k = 0; k < 4; ++k) intStrataBands[band++][i] = NH;
                }
            }
        }

        if (needRgbStrataSummary) {
            for (const auto& prefix : spectralChannelPrefixes) {
                auto& bands = rgbStrataBands.at(prefix);
                const std::vector<std::vector<float>>* perPrefix = StrataSpectralValueBuckets(cell, prefix);
                for (size_t s = 0; s < numStrataBuckets; ++s) {
                    std::vector<double> bucketValsD;
                    if (perPrefix && s < perPrefix->size()) {
                        const auto& bucketVals = (*perPrefix)[s];
                        bucketValsD.assign(bucketVals.begin(), bucketVals.end());
                    }
                    fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucketValsD, bucketValsD.size());
                    size_t base = s * kStrataSimpleStatNames.size();
                    if (b.count > 0) {
                        bands[base + 0][i] = static_cast<float>(b.mean);
                        bands[base + 1][i] = static_cast<float>(b.stddev);
                        bands[base + 2][i] = static_cast<float>(b.min);
                        bands[base + 3][i] = static_cast<float>(b.max);
                    } else {
                        for (size_t k = 0; k < 4; ++k) bands[base + k][i] = NH;
                    }
                }
            }
        }

        if (opts.enableExp && !cell.cellPoints.empty()) {
            fusion::metrics::ExperimentalMetricsOptions expOpts;
            expOpts.minHt = opts.minHt;
            expOpts.cellSize = res;
            expOpts.voxelSize = opts.voxelSize;
            auto expRes = fusion::metrics::ComputeExperimentalMetrics(cell.cellPoints, expOpts);
            auto expMap = fusion::metrics::GetExperimentalMetricsAsMap(expRes);
            for (const auto& name : expNames) expBands.at(name)[i] = static_cast<float>(expMap[name]);
        }

        // Release per-point memory immediately
        std::vector<float>().swap(cell.elevations);
        std::vector<float>().swap(cell.intensities);
        decltype(cell.cellPoints)().swap(cell.cellPoints);
        cell.extras.reset();
    };

    auto tSetup1 = std::chrono::steady_clock::now();
    double secScanSetup = std::chrono::duration<double>(tSetup1 - tTotal0).count();

    // 7. launch worker pool: one input file per worker at a time
    int workerCount = (std::max)(1, (std::min)(opts.numThreads, static_cast<int>(workQueue.size())));
    std::cout << "[GridMetrics] File-parallel mode: processing " << workQueue.size()
              << " input file(s) across " << workerCount << " worker thread(s) ("
              << globalCols << "x" << globalRows << " cells)...\n";

    struct PendingOverlapCell {
        uint32_t remaining{0};
        std::vector<std::pair<size_t, CellAccumulator>> parts;
    };
    constexpr size_t kNumStripes = 4096;
    std::array<std::mutex, kNumStripes> stripeMutexes;
    std::array<std::unordered_map<size_t, PendingOverlapCell>, kNumStripes> pendingByStripe;

    std::atomic<size_t> nextWorkIdx{0};
    std::atomic<size_t> completedFiles{0};
    std::mutex progressMutex;
    std::vector<std::exception_ptr> workerErrors(static_cast<size_t>(workerCount));

    auto workerFunc = [&](int workerIdx) {
        try {
            while (true) {
                size_t wIdx = nextWorkIdx.fetch_add(1);
                if (wIdx >= workQueue.size()) break;

                const ActiveFile& af = workQueue[wIdx];
                int localCols = af.c1 - af.c0 + 1;
                int localRows = af.r1 - af.r0 + 1;
                std::vector<CellAccumulator> localGrid(static_cast<size_t>(localCols) * static_cast<size_t>(localRows));

                bool fileHasRGB = fusion::metrics::PointFormatHasRGB(af.info.pointFormat);
                bool fileHasNIR = fusion::metrics::PointFormatHasNIR(af.info.pointFormat);
                auto onPoint = [&](const fusion::lidar::PointRecord& pt) {
                    if (!pointFilter.Keep(pt)) return;
                    if (opts.firstOnly && pt.returnNumber != 1) return;

                    int col = 0;
                    int row = 0;
                    if (!GlobalCellForPoint(pt.x, pt.y, gridSpec, globalCols, globalRows, col, row)) {
                        return;
                    }
                    if (col < af.c0 || col > af.c1 || row < af.r0 || row > af.r1) {
                        return;
                    }

                    double elevation = pt.z;
                    if (hasGround) {
                        auto gz = groundSampler.Sample(pt.x, pt.y);
                        if (!gz) return;
                        elevation -= opts.groundTransform.Apply(*gz);
                    }
                    elevation = opts.zTransform.Apply(elevation);

                    auto& cell = localGrid[static_cast<size_t>(row - af.r0) * static_cast<size_t>(localCols) + static_cast<size_t>(col - af.c0)];
                    cell.totalReturns++;
                    if (pt.returnNumber == 1) cell.firstReturns++;
                    {
                        int rnIdx = (pt.returnNumber >= 1 && pt.returnNumber <= 8) ? (pt.returnNumber - 1) : 8;
                        cell.returnNumberCounts[rnIdx]++;
                    }

                    if (hasOutlier && (elevation < outlierMin || elevation > outlierMax)) {
                        return;
                    }

                    if (opts.enableExp) {
                        cell.cellPoints.push_back({pt.x, pt.y, elevation});
                    }

                    if (elevation >= 0.0) cell.returnsAboveGround++;
                    if (elevation >= opts.heightCut) cell.returnsAboveHeightCut++;

                    if (!strata.empty()) {
                        size_t sIdx = fusion::metrics::AssignStratumIndex(elevation, strata);
                        auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                        extras.strataElevations[sIdx].push_back(static_cast<float>(elevation));
                        if (opts.enableRgbStrata) {
                            for (const auto& spec : spectralSelection.channels) {
                                if (!(spec.token == "N" ? fileHasNIR : fileHasRGB)) continue;
                                auto& perPrefix = extras.strataSpectralValues[spec.prefix];
                                if (perPrefix.size() != numStrataBuckets) {
                                    perPrefix.resize(numStrataBuckets);
                                }
                                perPrefix[sIdx].push_back(static_cast<float>(pt.*(spec.field)));
                            }
                        }
                    }

                    if (!opts.noIntensity && !intStrata.empty()) {
                        size_t sIdx = fusion::metrics::AssignStratumIndex(elevation, intStrata);
                        auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                        extras.strataIntensities[sIdx].push_back(static_cast<float>(pt.intensity));
                    }

                    if (elevation >= opts.minHt) {
                        cell.returnsAboveMinHt++;
                        cell.elevations.push_back(heightRounding.Round(elevation));
                        if (!opts.noIntensity) {
                            cell.intensities.push_back(static_cast<float>(pt.intensity));
                        }
                        if (!spectralSelection.channels.empty()) {
                            auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                            for (const auto& spec : spectralSelection.channels) {
                                if (!(spec.token == "N" ? fileHasNIR : fileHasRGB)) continue;
                                extras.spectralValues[spec.prefix].push_back(static_cast<float>(pt.*(spec.field)));
                            }
                        }
                    }
                };

                fusion::lidar::LASReader reader;
                std::string readerMessage;
                if (fusion::batch::OpenInputFile(reader, af.info.path, opts.reprojection, readerMessage)) {
                    const uint8_t actualFormat = reader.GetHeader().pointFormat;
                    fileHasRGB = fusion::metrics::PointFormatHasRGB(actualFormat);
                    fileHasNIR = fusion::metrics::PointFormatHasNIR(actualFormat);
                    if (reader.IsCOPC()) {
                        reader.ReadPointsInExtent(gridSpec.minX, gridSpec.minY, gridSpec.maxX, gridSpec.maxY, onPoint);
                    } else {
                        fusion::lidar::PointRecord pt;
                        while (reader.ReadNextPoint(pt)) {
                            onPoint(pt);
                        }
                    }
                    reader.Close();
                }

                // Flush this file's cells: single-file cells compute immediately
                // with no lock; multi-file cells merge under a striped lock and
                // compute once their last covering file finishes.
                for (int r = af.r0; r <= af.r1; ++r) {
                    size_t globalRowOff = static_cast<size_t>(r) * static_cast<size_t>(globalCols);
                    size_t localRowOff = static_cast<size_t>(r - af.r0) * static_cast<size_t>(localCols);
                    for (int c = af.c0; c <= af.c1; ++c) {
                        size_t globalIdx = globalRowOff + static_cast<size_t>(c);
                        CellAccumulator& localCell = localGrid[localRowOff + static_cast<size_t>(c - af.c0)];

                        uint32_t coverCount = coveringFileCount[globalIdx];
                        if (coverCount <= 1) {
                            if (localCell.totalReturns > 0) {
                                computeCellMetrics(globalIdx, localCell);
                            }
                            continue;
                        }

                        std::vector<std::pair<size_t, CellAccumulator>> readyParts;
                        bool isCellReady = false;
                        {
                            size_t stripe = globalIdx % kNumStripes;
                            std::lock_guard<std::mutex> lock(stripeMutexes[stripe]);
                            auto& stripeMap = pendingByStripe[stripe];
                            auto it = stripeMap.find(globalIdx);
                            if (it == stripeMap.end()) {
                                auto [insertedIt, _] = stripeMap.emplace(globalIdx, PendingOverlapCell{coverCount, {}});
                                it = insertedIt;
                            }
                            if (localCell.totalReturns > 0) {
                                it->second.parts.emplace_back(af.fileIndex, std::move(localCell));
                            }
                            it->second.remaining--;
                            if (it->second.remaining == 0) {
                                readyParts = std::move(it->second.parts);
                                stripeMap.erase(it);
                                isCellReady = true;
                            }
                        }

                        if (isCellReady && !readyParts.empty()) {
                            if (readyParts.size() == 1) {
                                computeCellMetrics(globalIdx, readyParts[0].second);
                            } else {
                                // Sort by original file index so floating-point
                                // sums in strata buckets are independent of thread order
                                std::sort(readyParts.begin(), readyParts.end(),
                                          [](const auto& a, const auto& b) { return a.first < b.first; });
                                CellAccumulator merged = std::move(readyParts[0].second);
                                for (size_t p = 1; p < readyParts.size(); ++p) {
                                    MergeCellAccumulator(merged, std::move(readyParts[p].second),
                                                         numStrataBuckets, numIntStrataBuckets);
                                }
                                computeCellMetrics(globalIdx, merged);
                            }
                        }
                    }
                }

                size_t done = completedFiles.fetch_add(1) + 1;
                {
                    std::lock_guard<std::mutex> lock(progressMutex);
                    std::cout << "[GridMetrics] Progress: " << done << "/" << workQueue.size()
                              << " (" << (done * 100 / workQueue.size()) << "%) files completed.\n";
                }
            }
        } catch (...) {
            workerErrors[static_cast<size_t>(workerIdx)] = std::current_exception();
        }
    };

    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(workerCount));
    for (int w = 0; w < workerCount; ++w) {
        workers.emplace_back(workerFunc, w);
    }
    for (auto& w : workers) {
        if (w.joinable()) w.join();
    }
    for (const auto& err : workerErrors) {
        if (err) std::rethrow_exception(err);
    }

    auto tCompute1 = std::chrono::steady_clock::now();
    double secFileCompute = std::chrono::duration<double>(tCompute1 - tSetup1).count();

    // 8. optional /surfstats over the completed global elevation grid
    std::vector<float> surfStatsAreaRatio, surfStatsRoughness;
    if (opts.enableSurfStats) {
        const std::vector<float>& sourceElev = (opts.surfStatsSource == "mean") ? surfSourceMean : surfSourceMax;
        fusion::metrics::SurfaceStatsGrid surfGrid = fusion::metrics::ComputeSurfaceStatsGrid(
            sourceElev, globalCols, globalRows, res, kSurfNoValue);
        surfStatsAreaRatio = std::move(surfGrid.surfaceAreaRatio);
        surfStatsRoughness = std::move(surfGrid.roughness);
        for (size_t i = 0; i < numCells; ++i) {
            if (surfStatsAreaRatio[i] == kSurfNoValue) surfStatsAreaRatio[i] = ND;
            if (surfStatsRoughness[i] == kSurfNoValue) surfStatsRoughness[i] = ND;
        }
    }
    auto tSurf1 = std::chrono::steady_clock::now();
    double secSurfStats = std::chrono::duration<double>(tSurf1 - tCompute1).count();

    // 9. assemble output raster band definitions in the exact order used by tiled mode
    struct BandDef {
        std::string name;
        const std::vector<float>& data;
    };
    std::vector<BandDef> bandDefs;
    for (size_t k = 0; k < elevColNames.size(); ++k) bandDefs.push_back({elevColNames[k], elevBands[k]});
    bandDefs.push_back({"ht_profile_area", elevProfileArea});
    bandDefs.push_back({"canopy_cover", bandCover});
    bandDefs.push_back({"point_density", bandDensity});
    for (size_t rn = 0; rn < returnNumberBands.size(); ++rn) {
        bandDefs.push_back({"r" + std::to_string(rn + 1) + "count", returnNumberBands[rn]});
    }
    bandDefs.push_back({"allcover", bandAllCover});
    bandDefs.push_back({"afcover", bandAfCover});
    bandDefs.push_back({"allabovemean", bandAllAboveMean});
    bandDefs.push_back({"allabovemode", bandAllAboveMode});
    bandDefs.push_back({"afabovemean", bandAfAboveMean});
    bandDefs.push_back({"afabovemode", bandAfAboveMode});
    if (!opts.noIntensity) {
        for (size_t k = 0; k < intColNames.size(); ++k) bandDefs.push_back({intColNames[k], intBands[k]});
    }
    for (const auto& prefix : spectralChannelPrefixes) {
        const auto& colNames = spectralColNames.at(prefix);
        const auto& bands = spectralBands.at(prefix);
        for (size_t k = 0; k < colNames.size(); ++k) bandDefs.push_back({colNames[k], bands[k]});
    }
    if (opts.enableSurfStats) {
        bandDefs.push_back({"surface_area_ratio", surfStatsAreaRatio});
        bandDefs.push_back({"roughness", surfStatsRoughness});
    }
    if (opts.enableStrataRaster) {
        for (size_t k = 0; k < heightStrataBandNames.size(); ++k) {
            bandDefs.push_back({heightStrataBandNames[k], heightStrataBands[k]});
        }
        for (size_t k = 0; k < intStrataBandNames.size(); ++k) {
            bandDefs.push_back({intStrataBandNames[k], intStrataBands[k]});
        }
    }
    if (opts.enableExp) {
        for (const auto& name : expNames) bandDefs.push_back({"exp_" + name, expBands.at(name)});
    }

    // 10. write output rasters
    //  - with /tilesize: slice the finished global grid into tile_XXXX.tif in
    //    parallel, build project_gridmetrics.vrt, and (with /merge) write
    //    project_gridmetrics_merged.tif straight from memory
    //  - without /tilesize: write the global GeoTIFF(s) directly
    if (opts.numThreads > 1 && CPLGetConfigOption("GDAL_NUM_THREADS", nullptr) == nullptr) {
        CPLSetConfigOption("GDAL_NUM_THREADS", std::to_string(opts.numThreads).c_str());
    }

    bool ioOk = true;
    bool isCog = parser.HasFlag("cog");
    double globalGeotransform[6] = { gridSpec.minX, res, 0.0, gridSpec.maxY, 0.0, -res };

    if (!opts.noRaster) {
        if (explicitTileSize) {
            std::vector<fusion::batch::TileInfo> tiles = fusion::batch::TileGridManager::GenerateTiles(gridSpec);
            std::vector<std::filesystem::path> tilePaths(tiles.size());
            std::vector<char> tileOk(tiles.size(), 0);
            std::atomic<size_t> nextTile{0};
            int tileWorkers = (std::max)(1, (std::min)(opts.numThreads, static_cast<int>(tiles.size())));

            auto writeTiles = [&]() {
                std::vector<float> sliceBuf;
                while (true) {
                    size_t ti = nextTile.fetch_add(1);
                    if (ti >= tiles.size()) break;

                    const auto& tile = tiles[ti];
                    int col0 = (std::max)(0, static_cast<int>(std::llround((tile.minX - gridSpec.minX) / res)));
                    int col1 = (std::min)(globalCols, static_cast<int>(std::llround((tile.maxX - gridSpec.minX) / res)));
                    int row0 = (std::max)(0, static_cast<int>(std::llround((gridSpec.maxY - tile.maxY) / res)));
                    int row1 = (std::min)(globalRows, static_cast<int>(std::llround((gridSpec.maxY - tile.minY) / res)));
                    int tCols = col1 - col0;
                    int tRows = row1 - row0;
                    if (tCols <= 0 || tRows <= 0) {
                        tileOk[ti] = 1;
                        continue;
                    }

                    std::filesystem::path outTif = outDir / (tile.name + ".tif");
                    double tileGT[6] = {
                        gridSpec.minX + col0 * res, res, 0.0,
                        gridSpec.maxY - row0 * res, 0.0, -res
                    };

                    // each band of the tile is copied out of the global grid just before it is written
                    fusion::raster::RasterFileSpec tileSpec;
                    tileSpec.cols = tCols;
                    tileSpec.rows = tRows;
                    tileSpec.projectionWKT = opts.projectionWKT;
                    std::copy(tileGT, tileGT + 6, tileSpec.geotransform);
                    tileSpec.isCog = isCog;
                    for (const auto& bandDef : bandDefs) tileSpec.bandNames.push_back(bandDef.name);
                    sliceBuf.resize(static_cast<size_t>(tCols) * static_cast<size_t>(tRows));
                    auto sliceBand = [&](size_t b) -> const std::vector<float>& {
                        const auto& src = bandDefs[b].data;
                        for (int r = 0; r < tRows; ++r) {
                            const float* srcRow = src.data() + static_cast<size_t>(row0 + r) * static_cast<size_t>(globalCols) + col0;
                            float* dstRow = sliceBuf.data() + static_cast<size_t>(r) * static_cast<size_t>(tCols);
                            std::copy(srcRow, srcRow + tCols, dstRow);
                        }
                        return sliceBuf;
                    };
                    std::string writeError;
                    bool ok = fusion::raster::WriteRasterFile(outTif, tileSpec, sliceBand, writeError);
                    if (!ok) std::cerr << "Error: " + writeError + "\n";
                    if (ok) {
                        tilePaths[ti] = outTif;
                        tileOk[ti] = 1;
                    }
                }
            };

            std::vector<std::thread> ioThreads;
            ioThreads.reserve(static_cast<size_t>(tileWorkers));
            for (int w = 0; w < tileWorkers; ++w) ioThreads.emplace_back(writeTiles);
            for (auto& t : ioThreads) if (t.joinable()) t.join();

            std::vector<std::filesystem::path> writtenTiles;
            for (size_t ti = 0; ti < tiles.size(); ++ti) {
                if (!tileOk[ti]) ioOk = false;
                if (!tilePaths[ti].empty()) writtenTiles.push_back(tilePaths[ti]);
            }

            if (opts.generateVRT && !writtenTiles.empty()) {
                std::filesystem::path vrtPath = outDir / "project_gridmetrics.vrt";
                std::cout << "[GridMetrics] Generating GDAL VRT at: " << vrtPath << "...\n";
                if (!fusion::raster::GDALRaster::BuildVRT(vrtPath, writtenTiles)) {
                    std::cerr << "Error: could not write " << vrtPath.string() << ".\n";
                    ioOk = false;
                }
            }

            if (opts.mergeGeoTIFF) {
                std::filesystem::path mergedTif = outDir / "project_gridmetrics_merged.tif";
                std::cout << "[GridMetrics] Writing merged global GeoTIFF directly: " << mergedTif << "...\n";
                if (!WriteBandsToRaster(mergedTif, globalCols, globalRows, bandDefs, opts.projectionWKT,
                                        globalGeotransform, -9999.0, isCog)) {
                    ioOk = false;
                }
            }
        } else if (opts.outputMode == "singleband") {
            std::string stem = parser.GetOption("outroot").value_or("project_gridmetrics");
            std::cout << "[GridMetrics] Writing " << bandDefs.size() << " single-band GeoTIFF rasters to: " << outDir << "...\n";
            std::atomic<size_t> nextBand{0};
            std::atomic<bool> anyFailed{false};
            int ioWorkers = (std::max)(1, (std::min)(opts.numThreads, static_cast<int>(bandDefs.size())));
            auto writeBands = [&]() {
                while (true) {
                    size_t b = nextBand.fetch_add(1);
                    if (b >= bandDefs.size()) break;
                    std::filesystem::path bpath = outDir / (stem + "_" + bandDefs[b].name + ".tif");
                    std::vector<BandDef> oneBand = {bandDefs[b]};
                    if (!WriteBandsToRaster(bpath, globalCols, globalRows, oneBand, opts.projectionWKT,
                                            globalGeotransform, -9999.0, isCog)) {
                        anyFailed.store(true);
                    }
                }
            };
            std::vector<std::thread> ioThreads;
            for (int w = 0; w < ioWorkers; ++w) ioThreads.emplace_back(writeBands);
            for (auto& t : ioThreads) if (t.joinable()) t.join();
            if (anyFailed.load()) ioOk = false;
        } else {
            std::filesystem::path outTif;
            if (auto outRoot = parser.GetOption("outroot")) {
                outTif = outDir / (*outRoot + "_gridmetrics.tif");
            } else if (opts.mergeGeoTIFF) {
                outTif = outDir / "project_gridmetrics_merged.tif";
            } else {
                outTif = outDir / "project_gridmetrics.tif";
            }
            std::cout << "[GridMetrics] Writing global GeoTIFF raster to: " << outTif
                      << " (" << bandDefs.size() << " bands)...\n";
            if (!WriteBandsToRaster(outTif, globalCols, globalRows, bandDefs, opts.projectionWKT,
                                    globalGeotransform, -9999.0, isCog)) {
                ioOk = false;
            }
        }
    }

    // 11. write optional per-cell metrics table
    if (wantTable) {
        constexpr double kNA = std::numeric_limits<double>::quiet_NaN();
        std::vector<std::string> columnNames = {"Col", "Row", "X", "Y", "TotalReturns", "FirstReturns"};
        for (const auto& name : elevColNames) columnNames.push_back(name);
        columnNames.push_back("ht_profile_area");
        columnNames.push_back("CanopyCover");
        columnNames.push_back("PointDensity");
        for (int rn = 1; rn <= 9; ++rn) columnNames.push_back("r" + std::to_string(rn) + "count");
        for (const char* n : {"allcover", "afcover", "allabovemean", "allabovemode", "afabovemean", "afabovemode"}) {
            columnNames.push_back(n);
        }
        if (!opts.noIntensity) {
            for (const auto& name : intColNames) columnNames.push_back(name);
        }
        for (const auto& prefix : spectralChannelPrefixes) {
            for (const auto& name : spectralColNames.at(prefix)) columnNames.push_back(name);
        }
        for (size_t s = 0; s < numStrataBuckets; ++s) {
            std::ostringstream stratumLabel;
            stratumLabel << std::setw(2) << std::setfill('0') << s;
            std::string prefix = "stratum_" + stratumLabel.str() + "_";
            for (const auto& name : fusion::metrics::StrataStatBundleColumnNames(prefix)) columnNames.push_back(name);
        }
        for (size_t s = 0; s < numIntStrataBuckets; ++s) {
            std::ostringstream stratumLabel;
            stratumLabel << std::setw(2) << std::setfill('0') << s;
            std::string prefix = "intstratum_" + stratumLabel.str() + "_";
            for (const auto& name : fusion::metrics::StrataStatBundleColumnNames(prefix)) columnNames.push_back(name);
        }
        if (needRgbStrataSummary) {
            for (const auto& prefix : spectralChannelPrefixes) {
                for (size_t s = 0; s < numStrataBuckets; ++s) {
                    std::ostringstream stratumLabel;
                    stratumLabel << std::setw(2) << std::setfill('0') << s;
                    std::string bandPrefix = prefix + "_stratum_" + stratumLabel.str() + "_";
                    for (const auto& stat : kStrataSimpleStatNames) columnNames.push_back(bandPrefix + stat);
                }
            }
        }
        if (opts.enableExp) {
            for (const auto& name : expNames) columnNames.push_back(name);
        }

        fusion::table::RowTableWriter tableWriter;
        if (!tableWriter.Open(opts.outputTablePath, columnNames)) {
            std::cerr << "Error: failed to open table output '" << opts.outputTablePath.string() << "'.\n";
            ioOk = false;
        } else {
            std::cout << "[GridMetrics] Writing per-cell metrics table to: " << opts.outputTablePath.string() << "...\n";
            std::vector<double> rowBuf;
            rowBuf.reserve(columnNames.size());
            size_t heightCountOffset = opts.enableStrataRaster ? 1 : 0;

            auto writeCellRow = [&](int localCol, int localRow, int globalCol, int globalRow) {
                size_t idx = static_cast<size_t>(globalRow) * static_cast<size_t>(globalCols) + static_cast<size_t>(globalCol);
                double x = gridSpec.minX + (globalCol + 0.5) * res;
                double y = gridSpec.maxY - (globalRow + 0.5) * res;
                bool cellEmpty = (cellTotalReturns[idx] == 0);

                rowBuf.clear();
                rowBuf.push_back(localCol);
                rowBuf.push_back(localRow);
                rowBuf.push_back(x);
                rowBuf.push_back(y);
                rowBuf.push_back(cellEmpty ? kNA : static_cast<double>(cellTotalReturns[idx]));
                rowBuf.push_back(cellEmpty ? kNA : static_cast<double>(cellFirstReturns[idx]));

                for (const auto& band : elevBands) rowBuf.push_back(band[idx]);
                rowBuf.push_back(elevProfileArea[idx]);
                rowBuf.push_back(bandCover[idx]);
                rowBuf.push_back(bandDensity[idx]);
                for (const auto& band : returnNumberBands) rowBuf.push_back(band[idx]);
                rowBuf.push_back(bandAllCover[idx]);
                rowBuf.push_back(bandAfCover[idx]);
                rowBuf.push_back(bandAllAboveMean[idx]);
                rowBuf.push_back(bandAllAboveMode[idx]);
                rowBuf.push_back(bandAfAboveMean[idx]);
                rowBuf.push_back(bandAfAboveMode[idx]);
                if (!opts.noIntensity) {
                    for (const auto& band : intBands) rowBuf.push_back(band[idx]);
                }
                for (const auto& prefix : spectralChannelPrefixes) {
                    for (const auto& band : spectralBands.at(prefix)) rowBuf.push_back(band[idx]);
                }
                for (size_t s = 0; s < numStrataBuckets; ++s) {
                    if (cellEmpty) {
                        for (int k = 0; k < 6; ++k) rowBuf.push_back(kNA);
                    } else {
                        size_t base = s * heightStrataStride + heightCountOffset;
                        for (size_t k = 0; k < 6; ++k) rowBuf.push_back(heightStrataBands[base + k][idx]);
                    }
                }
                for (size_t s = 0; s < numIntStrataBuckets; ++s) {
                    if (cellEmpty) {
                        for (int k = 0; k < 6; ++k) rowBuf.push_back(kNA);
                    } else {
                        size_t base = s * 6;
                        for (size_t k = 0; k < 6; ++k) rowBuf.push_back(intStrataBands[base + k][idx]);
                    }
                }
                if (needRgbStrataSummary) {
                    for (const auto& prefix : spectralChannelPrefixes) {
                        const auto& bands = rgbStrataBands.at(prefix);
                        for (size_t s = 0; s < numStrataBuckets; ++s) {
                            if (cellEmpty) {
                                for (int k = 0; k < 4; ++k) rowBuf.push_back(kNA);
                            } else {
                                size_t base = s * 4;
                                for (size_t k = 0; k < 4; ++k) rowBuf.push_back(bands[base + k][idx]);
                            }
                        }
                    }
                }
                if (opts.enableExp) {
                    for (const auto& name : expNames) rowBuf.push_back(expBands.at(name)[idx]);
                }
                tableWriter.WriteRow(rowBuf);
            };

            if (explicitTileSize) {
                std::vector<fusion::batch::TileInfo> tiles = fusion::batch::TileGridManager::GenerateTiles(gridSpec);
                for (const auto& tile : tiles) {
                    int col0 = (std::max)(0, static_cast<int>(std::llround((tile.minX - gridSpec.minX) / res)));
                    int col1 = (std::min)(globalCols, static_cast<int>(std::llround((tile.maxX - gridSpec.minX) / res)));
                    int row0 = (std::max)(0, static_cast<int>(std::llround((gridSpec.maxY - tile.maxY) / res)));
                    int row1 = (std::min)(globalRows, static_cast<int>(std::llround((gridSpec.maxY - tile.minY) / res)));
                    for (int r = row0; r < row1; ++r) {
                        for (int c = col0; c < col1; ++c) {
                            writeCellRow(c - col0, r - row0, c, r);
                        }
                    }
                }
            } else {
                for (int r = 0; r < globalRows; ++r) {
                    for (int c = 0; c < globalCols; ++c) {
                        writeCellRow(c, r, c, r);
                    }
                }
            }
            tableWriter.Close();
        }
    }

    // 12. write height rounding metadata and optional profile summary
    std::filesystem::path metaPath = outDir / "gridmetrics_meta.json";
    if (!fusion::metrics::WriteHeightRoundingMetadata(metaPath, heightRounding, "gridmetrics", commandLine, {outDir})) {
        std::cerr << "Warning: could not write " << metaPath.string() << ".\n";
    }

    auto tEnd = std::chrono::steady_clock::now();
    double secIO = std::chrono::duration<double>(tEnd - tSurf1).count();
    double secTotal = std::chrono::duration<double>(tEnd - tTotal0).count();

    if (enableProfile) {
        std::cout << "\n"
                  << "================================================================================\n"
                  << "GridMetrics File-Parallel Execution Profile\n"
                  << "================================================================================\n"
                  << std::left << std::setw(36) << "Section"
                  << std::right << std::setw(12) << "Time (s)"
                  << std::setw(12) << "Percent\n"
                  << "--------------------------------------------------------------------------------\n";
        auto printRow = [&](const char* name, double sec) {
            double pct = (secTotal > 0.0) ? (sec / secTotal * 100.0) : 0.0;
            std::cout << std::left << std::setw(36) << name
                      << std::right << std::setw(10) << std::fixed << std::setprecision(3) << sec << " s"
                      << std::setw(10) << std::fixed << std::setprecision(1) << pct << " %\n";
        };
        printRow("Header Scan & Ground Setup", secScanSetup);
        printRow("Parallel Read, Bin & Metrics", secFileCompute);
        if (opts.enableSurfStats) printRow("Global Surface Statistics", secSurfStats);
        printRow("GeoTIFF Raster & Table I/O", secIO);
        std::cout << "--------------------------------------------------------------------------------\n";
        printRow("Total Elapsed Time", secTotal);
        std::cout << "================================================================================\n\n";
    }

    if (ioOk) {
        fusion::batch::StatusMessenger::Instance().SendStatus("gridmetrics file-parallel processing completed successfully.");
    } else {
        fusion::batch::StatusMessenger::Instance().SendStatus("gridmetrics file-parallel processing encountered errors.");
    }
    return ioOk ? 0 : 1;
}

// Batch/tiled mode: tiles the input directory of LAS/LAZ files, buffers each
// tile, computes the same full metric set single-file mode does (elevation
// stat bundle, cover/density, return-number counts, intensity stats,
// spectral stats, strata/intstrata/rgbstrata table columns, surface stats,
// experimental metrics) per tile in-process (multithreaded via
// BatchPipeline), and mosaics the per-tile rasters into a VRT -- triggered
// when the positional input argument is a directory rather than a single
// file. /strata and /intstrata values are written as /strataraster bands
// (same bands as single-file mode) and/or /output-table columns;
// /rgbstrata values go to /output-table only.
static int RunBatchTiledMode(fusion::cli::ArgumentParser& parser, const std::filesystem::path& inputDir,
                              const std::filesystem::path& outDir, const fusion::lidar::PointFilter& pointFilter,
                              const std::string& groundPath, bool isRasterInput, bool nodataAsZero,
                              const std::string& commandLine) {
    // 1. the coordinate system options
    fusion::cli::CrsOptions crsOptions;
    {
        std::string crsError;
        if (!fusion::cli::CrsOptions::FromParser(parser, crsOptions, crsError)) {
            std::cerr << "Error: " << crsError << "\n";
            return 1;
        }
    }

    // Raster input (a folder of rasters, or one raster/VRT run with /tilesize):
    // a folder is mosaicked into one VRT file in the output folder, and every
    // tile reads its own window of that raster. When the rasters are in more
    // than one CRS, or /outcrs asks for another CRS, no mosaic is made:
    // every raster is read on its own and its pixel centers are converted.
    std::string rasterInputPath;
    fusion::raster::RasterInfo rasterInputInfo;
    std::vector<RasterSource> rasterSources;
    bool isRasterConverted = false;
    fusion::crs::CoordRef pointsCrs;   // the CRS of the points or pixels as the tiles read them
    fusion::lidar::Reprojection batchReprojection;
    if (isRasterInput) {

        // 2. the rasters and the CRS each declares
        std::vector<std::filesystem::path> rasterFiles;
        if (std::filesystem::is_directory(inputDir)) {
            rasterFiles = fusion::raster::GDALRaster::ListRasterFiles(inputDir);
        }else{
            rasterFiles.push_back(inputDir);
        }
        std::vector<fusion::raster::RasterInfo> rasterInfos;
        std::vector<fusion::crs::CoordRef> rasterCrs;
        for (size_t raster_i = 0; raster_i < rasterFiles.size(); ++raster_i) {
            fusion::raster::GDALRaster rasterProbe;
            if (!rasterProbe.Open(rasterFiles[raster_i])) {
                std::cerr << "Error: could not open input raster '" << rasterFiles[raster_i].string() << "'.\n";
                return 1;
            }
            rasterInfos.push_back(rasterProbe.GetInfo());
            std::string rasterCrsProblem;
            fusion::crs::CoordRef crs_i;
            if (!rasterProbe.GetInfo().projectionWKT.empty()) {
                crs_i = fusion::crs::CoordRef::FromText(rasterProbe.GetInfo().projectionWKT, rasterCrsProblem);
            }
            rasterCrs.push_back(crs_i);
            rasterProbe.Close();
        }
        if (rasterFiles.empty()) {
            std::cerr << "Error: no raster files found in " << inputDir.string() << ".\n";
            return 1;
        }

        // 3. choose the CRS the pixels are read in; /incrs replaces what each raster declares
        if (!crsOptions.inCrs.IsEmpty()) {
            for (size_t raster_i = 0; raster_i < rasterCrs.size(); ++raster_i) {
                rasterCrs[raster_i] = crsOptions.inCrs;
            }
        }
        fusion::cli::CrsOptions::InputCrsSurvey rasterSurvey = crsOptions.SurveyInputCrs(rasterCrs);
        if (!rasterSurvey.error.empty()) {
            std::cerr << "Error: " << rasterSurvey.error << "\n";
            return 1;
        }
        isRasterConverted = crsOptions.HasOutCrs() || rasterSurvey.isConversionNeeded;
        pointsCrs = rasterSurvey.targetCrs;

        if (!isRasterConverted) {

            // 4. one CRS: the folder is mosaicked and every tile reads the mosaic
            std::filesystem::path rasterPath = inputDir;
            if (std::filesystem::is_directory(inputDir)) {
                rasterPath = outDir / "input_raster_mosaic.vrt";
                if (!fusion::raster::GDALRaster::BuildVRTFromDirectory(inputDir, rasterPath)) {
                    std::cerr << "Error: could not mosaic the raster files in " << inputDir.string() << ".\n";
                    return 1;
                }
            }
            fusion::raster::GDALRaster rasterProbe;
            if (!rasterProbe.Open(rasterPath)) {
                std::cerr << "Error: could not open input raster '" << rasterPath.string() << "'.\n";
                return 1;
            }
            rasterInputInfo = rasterProbe.GetInfo();
            rasterProbe.Close();
            rasterInputPath = rasterPath.string();
            std::cout << "[GridMetrics] Tiled processing of raster input: " << rasterInputPath << " ("
                      << rasterInputInfo.width << "x" << rasterInputInfo.height << " pixels, cell size "
                      << rasterInputInfo.pixelWidth << "x" << rasterInputInfo.pixelHeight << ")\n";
        }else{

            // 5. convert the pixel centers of every raster that is not in the target CRS
            double unionMinX = std::numeric_limits<double>::max();
            double unionMinY = std::numeric_limits<double>::max();
            double unionMaxX = std::numeric_limits<double>::lowest();
            double unionMaxY = std::numeric_limits<double>::lowest();
            for (size_t raster_i = 0; raster_i < rasterFiles.size(); ++raster_i) {
                RasterSource source;
                source.path = rasterFiles[raster_i].string();
                source.info = rasterInfos[raster_i];
                double sourceMinX = source.info.minX;
                double sourceMinY = source.info.minY;
                double sourceMaxX = source.info.maxX;
                double sourceMaxY = source.info.maxY;
                const fusion::crs::CoordRef& crs_i = rasterCrs[raster_i];
                bool is_horizontal_different = !crs_i.IsEmpty() && !crs_i.IsConsistentHoriz(pointsCrs);
                bool is_unit_different = !crs_i.IsEmpty() && crsOptions.convertHeights && !crs_i.IsConsistentZUnits(pointsCrs);
                if (is_horizontal_different || is_unit_different) {
                    source.toTarget = &fusion::crs::CoordTransform::Get(crs_i, pointsCrs);
                    source.fromTarget = &fusion::crs::CoordTransform::Get(pointsCrs, crs_i);
                    bool is_extent_converted = source.toTarget->TransformExtent(
                        source.info.minX, source.info.minY, source.info.maxX, source.info.maxY
                        , sourceMinX, sourceMinY, sourceMaxX, sourceMaxY);
                    if (!is_extent_converted) {
                        std::cerr << "Error: the extent of raster '" << source.path << "' could not be converted to "
                                  << pointsCrs.Name() << ".\n";
                        return 1;
                    }
                }
                unionMinX = (std::min)(unionMinX, sourceMinX);
                unionMinY = (std::min)(unionMinY, sourceMinY);
                unionMaxX = (std::max)(unionMaxX, sourceMaxX);
                unionMaxY = (std::max)(unionMaxY, sourceMaxY);
                rasterSources.push_back(source);
            }

            // 6. the extent of all the rasters, in the target CRS, stands in for one raster's extent
            rasterInputInfo = rasterInfos[0];
            rasterInputInfo.minX = unionMinX;
            rasterInputInfo.minY = unionMinY;
            rasterInputInfo.maxX = unionMaxX;
            rasterInputInfo.maxY = unionMaxY;
            rasterInputInfo.projectionWKT = pointsCrs.WKT();
            rasterInputPath = rasterFiles[0].string();
            if (!rasterSurvey.summary.empty()) {
                std::cerr << "Warning: " << rasterSurvey.summary << "\n";
            }
            std::cout << "[GridMetrics] Tiled processing of " << rasterSources.size() << " raster file(s), each pixel center"
                      << " converted to " << pointsCrs.Name() << " (" << pointsCrs.Codes() << ") when it is in another system.\n";
        }
    }else{

        // 7. the CRS of every point file, and the CRS the points are read in
        std::vector<std::filesystem::path> pointFiles = fusion::lidar::ResolveInputFiles({inputDir.string()});
        std::vector<fusion::crs::CoordRef> allFileCrs = fusion::cli::CrsOptions::ReadPointFileCrs(pointFiles);
        std::vector<fusion::crs::CoordRef> pointFileCrs;
        for (size_t file_i = 0; file_i < pointFiles.size(); ++file_i) {
            // a file that cannot be read has no say in the coordinate system
            if (!fusion::lidar::InputFileLog::Instance().IsUnreadable(pointFiles[file_i])) {
                pointFileCrs.push_back(allFileCrs[file_i]);
            }
        }
        fusion::cli::CrsOptions::InputCrsSurvey pointSurvey = crsOptions.SurveyInputCrs(pointFileCrs);
        if (!pointSurvey.error.empty()) {
            std::cerr << "Error: " << pointSurvey.error << "\n";
            return 1;
        }
        pointsCrs = pointSurvey.targetCrs;
        if (crsOptions.HasOutCrs() || pointSurvey.isConversionNeeded) {
            batchReprojection = crsOptions.ToReprojection(pointSurvey.targetCrs);
        }
        if (!pointSurvey.summary.empty()) {
            std::cerr << "Warning: " << pointSurvey.summary << "\n";
        }
        if (crsOptions.HasOutCrs()) {
            std::cout << "[GridMetrics] Output coordinate system: " << crsOptions.outCrs.Name()
                      << " (" << crsOptions.outCrs.Codes() << "); points are converted to it as they are read.\n";
        }
    }

    // Without /extent, the project extent comes from the LAS/LAZ headers
    // (see ResolveProjectExtent), snapped outward to the cell size.
    fusion::batch::TileGridSpec gridSpec;
    bool hasExtent = false;
    if (auto ext = parser.GetOption("extent")) {
        std::stringstream ss(*ext);
        char ch;
        ss >> gridSpec.minX >> ch >> gridSpec.minY >> ch >> gridSpec.maxX >> ch >> gridSpec.maxY;
        hasExtent = true;
    }

    if (auto ts = parser.GetOption("tilesize")) {
        std::stringstream ss(*ts);
        char ch;
        ss >> gridSpec.tileSizeX >> ch >> gridSpec.tileSizeY;
    }

    if (auto buf = parser.GetOption("buffer")) {
        gridSpec.bufferDistance = std::stod(*buf);
    }

    gridSpec.resolution = std::stod(parser.GetOption("cellsize").value_or("10.0"));

    int batchThreads = std::stoi(parser.GetOption("threads").value_or("4"));
    std::vector<fusion::batch::InputFileInfo> scannedBatchFiles;
    std::string extentMessage;
    if (isRasterInput) {
        // pixels go straight to cells, so no buffer is read
        gridSpec.bufferDistance = 0.0;
        if (!fusion::batch::ResolveRasterProjectExtent(rasterInputInfo, hasExtent, gridSpec.resolution, gridSpec, extentMessage)) {
            std::cerr << "Error: " << extentMessage << "\n";
            return 1;
        }
    }else{
        scannedBatchFiles = fusion::batch::ScanInputFiles(inputDir, batchReprojection, batchThreads);
        if (!fusion::batch::ResolveProjectExtent(scannedBatchFiles, inputDir, hasExtent, gridSpec.resolution, gridSpec, extentMessage)) {
            std::cerr << "Error: " << extentMessage << "\n";
            return 1;
        }
    }
    if (!extentMessage.empty()) std::cout << "[GridMetrics] " << extentMessage << "\n";

    fusion::batch::PipelineJobOptions jobOpts;
    jobOpts.inputPointCloudDir = isRasterInput ? std::filesystem::path(rasterInputPath) : inputDir;
    jobOpts.reprojection = batchReprojection;
    jobOpts.outputDir = outDir;
    jobOpts.outputMode = parser.GetOption("output-mode").value_or("multiband");
    jobOpts.numThreads = batchThreads;
    jobOpts.hasInputFiles = true;
    jobOpts.inputFiles = scannedBatchFiles;
    jobOpts.generateVRT = true;
    jobOpts.mergeGeoTIFF = parser.HasFlag("merge");

    jobOpts.groundPath = groundPath;
    jobOpts.minHt = std::stod(parser.GetOption("minht").value_or("2.0"));
    jobOpts.heightCut = parser.GetOption("heightcut") ? std::stod(*parser.GetOption("heightcut")) : jobOpts.minHt;
    {
        jobOpts.zTransform = fusion::cli::ZTransform::FromParser(parser);
        jobOpts.groundTransform = fusion::cli::ZTransform::FromGroundParser(parser);
    }
    if (auto o = parser.GetOption("outlier")) jobOpts.outlier = *o;
    if (auto c = parser.GetOption("class")) jobOpts.pointClass = *c;
    jobOpts.firstOnly = parser.HasFlag("first");
    jobOpts.noIntensity = parser.HasFlag("nointensity") || isRasterInput;
    if (auto s = parser.GetOption("strata")) jobOpts.strata = *s;
    if (auto is = parser.GetOption("intstrata")) jobOpts.intStrata = *is;
    if (auto rgb = parser.GetOption("rgb")) jobOpts.rgb = *rgb;
    jobOpts.enableExp = parser.HasFlag("exp");
    jobOpts.enableSurfStats = parser.HasFlag("surfstats");
    jobOpts.surfStatsSource = parser.GetOption("surfstats-source").value_or("max");
    jobOpts.voxelSize = std::stod(parser.GetOption("voxelsize").value_or("20.0"));
    jobOpts.enableRgbStrata = parser.HasFlag("rgbstrata");
    if (isRasterInput) {
        // a raster has no spectral channels, intensity, return numbers, or classes
        if (!jobOpts.rgb.empty() || jobOpts.enableRgbStrata) {
            std::cerr << "Warning: /rgb and /rgbstrata do not apply to raster input -- ignored.\n";
        }
        jobOpts.rgb.clear();
        jobOpts.enableRgbStrata = false;
        if (parser.WasExplicit("class") || parser.WasExplicit("return")) {
            std::cerr << "Warning: /class and /return do not apply to raster input -- ignored.\n";
        }
    }
    jobOpts.noRaster = parser.HasFlag("noraster");
    jobOpts.enableStrataRaster = parser.HasFlag("strataraster") && !jobOpts.noRaster;
    if (parser.WasExplicit("output-table")) {
        jobOpts.outputTablePath = *parser.GetOption("output-table");
    }

    // stratum values reach the output only through /strataraster bands or
    // the /output-table table -- say so rather than silently computing and
    // discarding them
    bool wantsStrata = !jobOpts.strata.empty() || !jobOpts.intStrata.empty();
    if (wantsStrata && !jobOpts.enableStrataRaster && jobOpts.outputTablePath.empty()) {
        std::cerr << "Warning: /strata and /intstrata values are written only with /strataraster (raster bands) "
                     "or /output-table (table columns) -- neither was given, so no stratum output will be written.\n";
    }
    if (jobOpts.enableRgbStrata && jobOpts.outputTablePath.empty()) {
        std::cerr << "Warning: in batch mode /rgbstrata values are written only to /output-table -- "
                     "none was given, so no /rgbstrata output will be written.\n";
    }

    fusion::metrics::SentinelPolicy batchSentinel;
    batchSentinel.nodata = fusion::metrics::ParseSentinelOption(parser.GetOption("nodata").value_or("NA"));
    batchSentinel.noheight = fusion::metrics::ParseSentinelOption(parser.GetOption("noheight").value_or("0"));
    jobOpts.nodataValue = batchSentinel.nodata.value;
    jobOpts.noheightValue = batchSentinel.noheight.value;

    // Resolve the union of spectral channels (for /rgb) across all readable
    // input files and the coordinate reference system (WKT) so every tile's
    // table schema and raster CRS match without adding fake zeros from files
    // whose point format lacks RGB or NIR.
    if (isRasterInput) {
        jobOpts.projectionWKT = rasterInputInfo.projectionWKT;
    }else{
        if (!jobOpts.rgb.empty()) {
            jobOpts.spectralUnionResolved = true;
            for (const auto& f : scannedBatchFiles) {
                if (fusion::metrics::PointFormatHasRGB(f.pointFormat)) jobOpts.anyFileHasRGB = true;
                if (fusion::metrics::PointFormatHasNIR(f.pointFormat)) jobOpts.anyFileHasNIR = true;
                if (jobOpts.pointFormat == 0 && f.pointFormat != 0) jobOpts.pointFormat = f.pointFormat;
            }
            auto unionSel = fusion::metrics::ParseSpectralChannelsForFlags(jobOpts.rgb, jobOpts.anyFileHasRGB, jobOpts.anyFileHasNIR);
            for (const auto& token : unionSel.unknownTokens) {
                std::cerr << "Warning: /rgb channel '" << token << "' is not available in any input file -- skipped.\n";
            }
        }
        for (const auto& f : scannedBatchFiles) {
            fusion::lidar::LASReader probeReader;
            if (probeReader.Open(f.path)) {
                jobOpts.projectionWKT = fusion::crs::OutputWktFromLasHeader(probeReader.GetHeader());
                probeReader.Close();
                if (!jobOpts.projectionWKT.empty()) break;
            }
        }
    }

    // Converted points are written in the target CRS, whatever the files declared
    if (batchReprojection.IsActive()) {
        jobOpts.projectionWKT = batchReprojection.target.WKT();
    }

    // Fall back to ground DEM projection if point clouds carried no WKT VLR
    if (jobOpts.projectionWKT.empty() && !jobOpts.groundPath.empty()) {
        fusion::raster::GDALRaster groundProbe;
        if (groundProbe.Open(jobOpts.groundPath)) {
            jobOpts.projectionWKT = groundProbe.GetInfo().projectionWKT;
            groundProbe.Close();
        }
    }

    // Height rounding for the ht_* metrics (see HeightRounding.h): units
    // from /zunits or the CRS, off with /zexact
    fusion::metrics::HeightRounding heightRounding;
    std::string roundingError;
    if (!fusion::metrics::ResolveHeightRounding(parser.HasFlag("zexact"), parser.GetOption("zunits").value_or(""),
                                                jobOpts.projectionWKT, heightRounding, roundingError)) {
        std::cerr << "Error: " << roundingError << "\n";
        return 1;
    }
    if (heightRounding.isEnabled) {
        std::cout << "[GridMetrics] Rounding heights to 1/" << heightRounding.multiplier << " " << heightRounding.units
                  << " for the ht_* metrics (units from " << heightRounding.unitsSource << "; /zexact turns this off).\n";
    } else {
        std::cout << "[GridMetrics] Heights are not rounded: " << heightRounding.disabledReason << ".\n";
    }

    fusion::batch::StatusMessenger::Instance().SetLogFile(jobOpts.outputDir / "gridmetrics_batch.log");

    // A ground raster in another CRS than the points or pixels is read at each
    // point converted to the raster's CRS
    fusion::cli::CrsOptions::GroundConversion groundConversion;
    if (!jobOpts.groundPath.empty()) {
        fusion::raster::GDALRaster groundProbeForCrs;
        if (groundProbeForCrs.Open(jobOpts.groundPath)) {
            groundConversion = crsOptions.PrepareGroundConversion(pointsCrs, groundProbeForCrs.GetInfo().projectionWKT);
            groundProbeForCrs.Close();
        }
        if (!groundConversion.error.empty()) {
            std::cerr << "Error: " << groundConversion.error << "\n";
            return 1;
        }
        if (!groundConversion.warning.empty()) {
            std::cerr << "Warning: " << groundConversion.warning << "\n";
        }
    }

    // Point-cloud directory input: use file-driven parallelism whenever the
    // global output grid fits under the 32 GB cap; fall back to BatchPipeline
    // tiled mode when it exceeds the cap.
    if (!isRasterInput) {
        fusion::batch::StatusMessenger::Instance().SendStatus("Initializing gridmetrics file-parallel pipeline...");
        int fpResult = RunBatchFileParallelMode(parser, inputDir, outDir, gridSpec, jobOpts,
                                                pointFilter, heightRounding, groundConversion, commandLine);
        if (fpResult >= 0) {
            return fpResult;
        }
    }

    fusion::batch::StatusMessenger::Instance().SendStatus("Initializing gridmetrics batch/tiled pipeline...");

    // The merged raster is written here after the tiles, so that a failure is
    // noticed and the file gets its name only once it is complete.
    bool isMergeWanted = jobOpts.mergeGeoTIFF;
    jobOpts.mergeGeoTIFF = false;
    bool isCog = parser.HasFlag("cog");
    std::mutex failedTilesMutex;
    std::vector<std::string> failedTiles;

    fusion::batch::BatchPipeline pipeline(gridSpec, jobOpts);

    auto computeTile = [isCog, gridSpec, pointFilter, isRasterInput, rasterInputPath, nodataAsZero, heightRounding, groundConversion, isRasterConverted, rasterSources](const fusion::batch::TileInfo& tile, const fusion::batch::PipelineJobOptions& opts) -> bool {
        std::filesystem::path outTif = opts.outputDir / (tile.name + ".tif");

        double res = gridSpec.resolution;
        int cols = static_cast<int>(std::ceil((tile.maxX - tile.minX) / res));
        int rows = static_cast<int>(std::ceil((tile.maxY - tile.minY) / res));
        if (cols <= 0) cols = 1;
        if (rows <= 0) rows = 1;

        double outlierMin = -99999.0, outlierMax = 99999.0;
        bool hasOutlier = false;
        if (!opts.outlier.empty()) {
            auto vals = ParseFloatList(opts.outlier);
            if (vals.size() >= 2) {
                outlierMin = vals[0];
                outlierMax = vals[1];
                hasOutlier = true;
            }
        }

        fusion::raster::GDALRaster groundRaster;
        bool hasGround = false;
        if (!opts.groundPath.empty()) {
            // checked once before tiling, so a failure here fails the tile
            // rather than computing it from raw elevations
            if (!groundRaster.Open(opts.groundPath)) return false;
            hasGround = true;
        }

        // ground lookups read the ground raster's in-memory band directly
        // (same values as GetElevation(), see BilinearSampler)
        fusion::raster::BilinearSampler groundSampler(groundRaster);
        if (groundConversion.IsActive()) {
            groundSampler.SetPointConversion(groundConversion.pointsToGround, groundConversion.valueFactor);
        }

        fusion::metrics::SpectralChannelSelection spectralSelection;
        if (!opts.rgb.empty()) {
            spectralSelection = opts.spectralUnionResolved
                ? fusion::metrics::ParseSpectralChannelsForFlags(opts.rgb, opts.anyFileHasRGB, opts.anyFileHasNIR)
                : fusion::metrics::ParseSpectralChannels(opts.rgb, opts.pointFormat);
        }

        std::vector<double> strata = !opts.strata.empty() ? ParseFloatList(opts.strata) : std::vector<double>{};
        std::vector<double> intStrata = !opts.intStrata.empty() ? ParseFloatList(opts.intStrata) : strata;

        // Bucket counts for this run, constant across every cell -- used
        // both to lazily size CellAccumulator::Extras the first time a
        // given cell needs it (point loop below) and as the fixed output
        // column/band count downstream (a cell's own extras may be null
        // even when these are nonzero, e.g. a cell with zero points).
        size_t numStrataBuckets = strata.empty() ? 0 : strata.size() + 1;
        size_t numIntStrataBuckets = (intStrata.empty() || opts.noIntensity) ? 0 : intStrata.size() + 1;

        // No per-cell strata/intstrata/spectral containers are allocated
        // here -- CellAccumulator::extras is left null for all cols*rows
        // cells and only allocated lazily, per cell, in the point loop
        // below (see the big comment on CellAccumulator::Extras).
        std::vector<CellAccumulator> grid(cols * rows);

        // Track the current input file's spectral channels so mixed-format
        // folders never inject fake zeros from files without RGB or NIR.
        bool curFileHasRGB = false;
        bool curFileHasNIR = false;
        auto onInputFile = [&](const fusion::lidar::LASHeaderInfo& h) {
            curFileHasRGB = fusion::metrics::PointFormatHasRGB(h.pointFormat);
            curFileHasNIR = fusion::metrics::PointFormatHasNIR(h.pointFormat);
        };

        // Read the tile's points: every input file overlapping its buffered
        // extent, read directly or from the split file BatchPipeline wrote
        // when several tiles share one input file (see ForEachTilePoint)
        auto onPoint = [&](const fusion::lidar::PointRecord& pt) {
            if (!isRasterInput && !pointFilter.Keep(pt)) {
                return;
            }

            if (opts.firstOnly && pt.returnNumber != 1) {
                return;
            }

            // buffer points are read but never given a cell, so
            // a point near a tile seam is counted by one tile only
            int col = 0;
            int row = 0;
            if (fusion::batch::TileCellForPoint(pt.x, pt.y, tile, gridSpec, cols, rows, col, row)) {
                double elevation = pt.z;
                // a /nodata-as-zero pixel already is zero height above ground
                bool isZeroFillPixel = isRasterInput && pt.synthetic;
                if (hasGround && !isZeroFillPixel) {
                    auto gz = groundSampler.Sample(pt.x, pt.y);
                    if (!gz) {
                        return;
                    }
                    elevation -= opts.groundTransform.Apply(*gz);
                }
                elevation = opts.zTransform.Apply(elevation);

                auto& cell = grid[row * cols + col];
                cell.totalReturns++;
                if (pt.returnNumber == 1) cell.firstReturns++;
                {
                    int rnIdx = (pt.returnNumber >= 1 && pt.returnNumber <= 8) ? (pt.returnNumber - 1) : 8;
                    cell.returnNumberCounts[rnIdx]++;
                }

                if (hasOutlier && (elevation < outlierMin || elevation > outlierMax)) {
                    return;
                }

                if (opts.enableExp) {
                    cell.cellPoints.push_back({pt.x, pt.y, elevation});
                }

                if (elevation >= 0.0) cell.returnsAboveGround++;
                if (elevation >= opts.heightCut) cell.returnsAboveHeightCut++;

                if (!strata.empty()) {
                    size_t sIdx = fusion::metrics::AssignStratumIndex(elevation, strata);
                    auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                    extras.strataElevations[sIdx].push_back(static_cast<float>(elevation));
                    if (opts.enableRgbStrata) {
                        for (const auto& spec : spectralSelection.channels) {
                            if (!(spec.token == "N" ? curFileHasNIR : curFileHasRGB)) continue;
                            auto& perPrefix = extras.strataSpectralValues[spec.prefix];
                            if (perPrefix.size() != numStrataBuckets) {
                                perPrefix.resize(numStrataBuckets);
                            }
                            perPrefix[sIdx].push_back(static_cast<float>(pt.*(spec.field)));
                        }
                    }
                }

                if (!opts.noIntensity && !intStrata.empty()) {
                    size_t sIdx = fusion::metrics::AssignStratumIndex(elevation, intStrata);
                    auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                    extras.strataIntensities[sIdx].push_back(static_cast<float>(pt.intensity));
                }

                if (elevation >= opts.minHt) {
                    cell.returnsAboveMinHt++;
                    cell.elevations.push_back(heightRounding.Round(elevation));
                    if (!opts.noIntensity) {
                        cell.intensities.push_back(static_cast<float>(pt.intensity));
                    }
                    if (!spectralSelection.channels.empty()) {
                        auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                        for (const auto& spec : spectralSelection.channels) {
                            if (!(spec.token == "N" ? curFileHasNIR : curFileHasRGB)) continue;
                            extras.spectralValues[spec.prefix].push_back(static_cast<float>(pt.*(spec.field)));
                        }
                    }
                }
            }
        };

        // read the tile's pixels (raster input) or points (point cloud input)
        bool pointsRead = false;
        if (isRasterInput) {
            if (isRasterConverted) {
                pointsRead = ForEachTilePixelConverted(rasterSources, tile, nodataAsZero, onPoint);
            }else{
                pointsRead = ForEachTilePixel(rasterInputPath, tile, nodataAsZero, onPoint);
            }
        }else{
            pointsRead = fusion::batch::ForEachTilePoint(tile, opts.inputPointCloudDir, onInputFile, onPoint, opts.reprojection);
        }
        if (!pointsRead) return false;

        size_t numCells = static_cast<size_t>(cols) * rows;
        float ND = opts.nodataValue;

        std::vector<std::string> elevColNames = fusion::metrics::PointStatBundleColumnNames("ht_");
        std::vector<std::string> intColNames = fusion::metrics::PointStatBundleColumnNames("int_");
        std::vector<std::vector<float>> elevBands(elevColNames.size(), std::vector<float>(numCells, ND));
        std::vector<std::vector<float>> intBands(intColNames.size(), std::vector<float>(numCells, ND));
        std::vector<float> elevProfileArea(numCells, ND);

        constexpr float kSurfNoValue = -3.0e38f;
        std::vector<float> surfSourceMax(opts.enableSurfStats ? numCells : 0, kSurfNoValue);
        std::vector<float> surfSourceMean(opts.enableSurfStats ? numCells : 0, kSurfNoValue);

        std::vector<float> bandCover(numCells, ND), bandDensity(numCells, ND);
        std::vector<std::vector<float>> returnNumberBands(9, std::vector<float>(numCells, ND));
        std::vector<float> bandAllCover(numCells, ND), bandAfCover(numCells, ND);
        std::vector<float> bandAllAboveMean(numCells, ND), bandAllAboveMode(numCells, ND);
        std::vector<float> bandAfAboveMean(numCells, ND), bandAfAboveMode(numCells, ND);

        std::vector<std::string> spectralChannelPrefixes;
        std::map<std::string, std::vector<std::string>> spectralColNames;
        std::map<std::string, std::vector<std::vector<float>>> spectralBands;
        for (const auto& spec : spectralSelection.channels) {
            spectralChannelPrefixes.push_back(spec.prefix);
            auto colNames = fusion::metrics::PointStatBundleColumnNames(spec.prefix + "_");
            spectralBands[spec.prefix] = std::vector<std::vector<float>>(colNames.size(), std::vector<float>(numCells, ND));
            spectralColNames[spec.prefix] = std::move(colNames);
        }

        std::vector<std::string> expNames;
        std::map<std::string, std::vector<float>> expBands;
        if (opts.enableExp) {
            expNames = fusion::metrics::GetExperimentalMetricsNames();
            for (const auto& name : expNames) expBands[name] = std::vector<float>(numCells, ND);
        }

        for (size_t i = 0; i < numCells; ++i) {
            auto& cell = grid[i];
            if (cell.totalReturns == 0) continue;

            if (!cell.elevations.empty()) {
                // rounded heights are put in order by counting, not by a general sort
                fusion::metrics::PointStatBundle bundle;
                if (heightRounding.isEnabled) {
                    fusion::metrics::SortRoundedHeights(cell.elevations, heightRounding.multiplier);
                    bundle = fusion::metrics::ComputePointStatBundleFromSorted(cell.elevations);
                } else {
                    bundle = fusion::metrics::ComputePointStatBundle(cell.elevations);
                }
                std::vector<float> vals = fusion::metrics::PointStatBundleAsVector(bundle);
                for (size_t k = 0; k < vals.size(); ++k) elevBands[k][i] = vals[k];
                elevProfileArea[i] = fusion::metrics::ComputeProfileArea(bundle);
                if (opts.enableSurfStats) {
                    surfSourceMax[i] = bundle.max;
                    surfSourceMean[i] = bundle.mean;
                }
                for (float v : cell.elevations) {
                    if (v > bundle.mean) cell.returnsAboveMean++;
                    if (v > bundle.mode) cell.returnsAboveMode++;
                }
            } else {
                float NH = opts.noheightValue;
                for (auto& band : elevBands) band[i] = NH;
                elevProfileArea[i] = NH;
            }

            int denom = opts.firstOnly ? cell.firstReturns : cell.totalReturns;
            if (denom > 0) {
                bandCover[i] = static_cast<float>(100.0 * cell.returnsAboveHeightCut / denom);
            }
            bandDensity[i] = static_cast<float>(cell.totalReturns / (res * res));

            for (size_t rn = 0; rn < returnNumberBands.size(); ++rn) {
                returnNumberBands[rn][i] = static_cast<float>(cell.returnNumberCounts[rn]);
            }
            bandAllCover[i] = static_cast<float>(100.0 * cell.returnsAboveHeightCut / cell.totalReturns);
            if (cell.firstReturns > 0) {
                bandAfCover[i] = static_cast<float>(100.0 * cell.returnsAboveHeightCut / cell.firstReturns);
            }
            bandAllAboveMean[i] = static_cast<float>(100.0 * cell.returnsAboveMean / cell.totalReturns);
            bandAllAboveMode[i] = static_cast<float>(100.0 * cell.returnsAboveMode / cell.totalReturns);
            if (cell.firstReturns > 0) {
                bandAfAboveMean[i] = static_cast<float>(100.0 * cell.returnsAboveMean / cell.firstReturns);
                bandAfAboveMode[i] = static_cast<float>(100.0 * cell.returnsAboveMode / cell.firstReturns);
            }

            if (!opts.noIntensity) {
                if (!cell.intensities.empty()) {
                    fusion::metrics::PointStatBundle intBundle = fusion::metrics::ComputePointStatBundle(cell.intensities);
                    std::vector<float> intVals = fusion::metrics::PointStatBundleAsVector(intBundle);
                    for (size_t k = 0; k < intVals.size(); ++k) intBands[k][i] = intVals[k];
                } else {
                    float NH = opts.noheightValue;
                    for (auto& band : intBands) band[i] = NH;
                }
            }

            for (const auto& prefix : spectralChannelPrefixes) {
                const std::vector<float>* vals_ptr = SpectralValueBucket(cell, prefix);
                auto& bands = spectralBands[prefix];
                if (vals_ptr && !vals_ptr->empty()) {
                    fusion::metrics::PointStatBundle bundle = fusion::metrics::ComputePointStatBundle(*vals_ptr);
                    std::vector<float> vals = fusion::metrics::PointStatBundleAsVector(bundle);
                    for (size_t k = 0; k < vals.size(); ++k) bands[k][i] = vals[k];
                } else {
                    float NH = opts.noheightValue;
                    for (auto& band : bands) band[i] = NH;
                }
            }

            if (opts.enableExp && !cell.cellPoints.empty()) {
                fusion::metrics::ExperimentalMetricsOptions expOpts;
                expOpts.minHt = opts.minHt;
                expOpts.cellSize = res;
                expOpts.voxelSize = opts.voxelSize;
                auto expRes = fusion::metrics::ComputeExperimentalMetrics(cell.cellPoints, expOpts);
                auto expMap = fusion::metrics::GetExperimentalMetricsAsMap(expRes);
                for (const auto& name : expNames) expBands[name][i] = static_cast<float>(expMap[name]);
            }
        }

        std::vector<float> surfStatsAreaRatio, surfStatsRoughness;
        if (opts.enableSurfStats) {
            const std::vector<float>& sourceElev = (opts.surfStatsSource == "mean") ? surfSourceMean : surfSourceMax;
            fusion::metrics::SurfaceStatsGrid surfGrid = fusion::metrics::ComputeSurfaceStatsGrid(
                sourceElev, cols, rows, res, kSurfNoValue);
            surfStatsAreaRatio = std::move(surfGrid.surfaceAreaRatio);
            surfStatsRoughness = std::move(surfGrid.roughness);
            for (size_t i = 0; i < numCells; ++i) {
                if (surfStatsAreaRatio[i] == kSurfNoValue) surfStatsAreaRatio[i] = ND;
                if (surfStatsRoughness[i] == kSurfNoValue) surfStatsRoughness[i] = ND;
            }
        }

        struct BandDef {
            std::string name;
            const std::vector<float>& data;
        };

        std::vector<BandDef> bandDefs;
        for (size_t k = 0; k < elevColNames.size(); ++k) bandDefs.push_back({elevColNames[k], elevBands[k]});
        bandDefs.push_back({"ht_profile_area", elevProfileArea});
        bandDefs.push_back({"canopy_cover", bandCover});
        bandDefs.push_back({"point_density", bandDensity});
        for (size_t rn = 0; rn < returnNumberBands.size(); ++rn) {
            bandDefs.push_back({"r" + std::to_string(rn + 1) + "count", returnNumberBands[rn]});
        }
        bandDefs.push_back({"allcover", bandAllCover});
        bandDefs.push_back({"afcover", bandAfCover});
        bandDefs.push_back({"allabovemean", bandAllAboveMean});
        bandDefs.push_back({"allabovemode", bandAllAboveMode});
        bandDefs.push_back({"afabovemean", bandAfAboveMean});
        bandDefs.push_back({"afabovemode", bandAfAboveMode});
        if (!opts.noIntensity) {
            for (size_t k = 0; k < intColNames.size(); ++k) bandDefs.push_back({intColNames[k], intBands[k]});
        }
        for (const auto& prefix : spectralChannelPrefixes) {
            const auto& colNames = spectralColNames[prefix];
            const auto& bands = spectralBands[prefix];
            for (size_t k = 0; k < colNames.size(); ++k) bandDefs.push_back({colNames[k], bands[k]});
        }
        if (opts.enableSurfStats) {
            bandDefs.push_back({"surface_area_ratio", surfStatsAreaRatio});
            bandDefs.push_back({"roughness", surfStatsRoughness});
        }
        StrataRasterBands strataRasterBands;
        if (opts.enableStrataRaster) {
            strataRasterBands = BuildStrataRasterBands(grid, numStrataBuckets, numIntStrataBuckets, res,
                                                       ND, opts.noheightValue);
        }
        for (size_t k = 0; k < strataRasterBands.names.size(); ++k) {
            bandDefs.push_back({strataRasterBands.names[k], strataRasterBands.data[k]});
        }
        if (opts.enableExp) {
            for (const auto& name : expNames) bandDefs.push_back({"exp_" + name, expBands[name]});
        }

        double geotransform[6] = { tile.minX, res, 0.0, tile.maxY, 0.0, -res };

        if (!opts.noRaster) {
            if (!WriteBandsToRaster(outTif, cols, rows, bandDefs, opts.projectionWKT, geotransform, -9999.0, isCog)) {
                return false;
            }
        }

        if (!opts.outputTablePath.empty()) {
            constexpr double kNA = std::numeric_limits<double>::quiet_NaN();
            std::filesystem::path tileTablePath = opts.outputDir / (tile.name + opts.outputTablePath.extension().string());

            std::vector<std::string> columnNames = {"Col", "Row", "X", "Y", "TotalReturns", "FirstReturns"};
            for (const auto& name : elevColNames) columnNames.push_back(name);
            columnNames.push_back("ht_profile_area");
            columnNames.push_back("CanopyCover");
            columnNames.push_back("PointDensity");
            for (int rn = 1; rn <= 9; ++rn) columnNames.push_back("r" + std::to_string(rn) + "count");
            for (const char* n : {"allcover", "afcover", "allabovemean", "allabovemode", "afabovemean", "afabovemode"}) {
                columnNames.push_back(n);
            }
            if (!opts.noIntensity) {
                for (const auto& name : intColNames) columnNames.push_back(name);
            }
            for (const auto& prefix : spectralChannelPrefixes) {
                for (const auto& name : spectralColNames[prefix]) columnNames.push_back(name);
            }
            for (size_t s = 0; !strata.empty() && s < strata.size() + 1; ++s) {
                std::ostringstream stratumLabel;
                stratumLabel << std::setw(2) << std::setfill('0') << s;
                std::string prefix = "stratum_" + stratumLabel.str() + "_";
                for (const auto& name : fusion::metrics::StrataStatBundleColumnNames(prefix)) columnNames.push_back(name);
            }
            for (size_t s = 0; !intStrata.empty() && !opts.noIntensity && s < intStrata.size() + 1; ++s) {
                std::ostringstream stratumLabel;
                stratumLabel << std::setw(2) << std::setfill('0') << s;
                std::string prefix = "intstratum_" + stratumLabel.str() + "_";
                for (const auto& name : fusion::metrics::StrataStatBundleColumnNames(prefix)) columnNames.push_back(name);
            }
            if (opts.enableRgbStrata) {
                for (const auto& prefix : spectralChannelPrefixes) {
                    for (size_t s = 0; s < strata.size() + 1; ++s) {
                        std::ostringstream stratumLabel;
                        stratumLabel << std::setw(2) << std::setfill('0') << s;
                        std::string bandPrefix = prefix + "_stratum_" + stratumLabel.str() + "_";
                        columnNames.push_back(bandPrefix + "mean");
                        columnNames.push_back(bandPrefix + "stddev");
                        columnNames.push_back(bandPrefix + "min");
                        columnNames.push_back(bandPrefix + "max");
                    }
                }
            }
            if (opts.enableExp) {
                for (const auto& name : expNames) columnNames.push_back(name);
            }

            fusion::table::RowTableWriter tableWriter;
            if (!tableWriter.Open(tileTablePath, columnNames)) {
                std::cerr << "Error: failed to open table output '" + tileTablePath.string() + "'.\n";
                return false;
            } else {
                for (int r = 0; r < rows; ++r) {
                    for (int c = 0; c < cols; ++c) {
                        size_t idx = static_cast<size_t>(r) * cols + c;
                        const auto& cell = grid[idx];
                        double x = tile.minX + (c + 0.5) * res;
                        double y = tile.maxY - (r + 0.5) * res;
                        bool cellEmpty = (cell.totalReturns == 0);

                        std::vector<double> row;
                        row.push_back(c);
                        row.push_back(r);
                        row.push_back(x);
                        row.push_back(y);
                        row.push_back(cellEmpty ? kNA : static_cast<double>(cell.totalReturns));
                        row.push_back(cellEmpty ? kNA : static_cast<double>(cell.firstReturns));

                        for (const auto& band : elevBands) row.push_back(band[idx]);
                        row.push_back(elevProfileArea[idx]);
                        row.push_back(bandCover[idx]);
                        row.push_back(bandDensity[idx]);
                        for (const auto& band : returnNumberBands) row.push_back(band[idx]);
                        row.push_back(bandAllCover[idx]);
                        row.push_back(bandAfCover[idx]);
                        row.push_back(bandAllAboveMean[idx]);
                        row.push_back(bandAllAboveMode[idx]);
                        row.push_back(bandAfAboveMean[idx]);
                        row.push_back(bandAfAboveMode[idx]);
                        if (!opts.noIntensity) {
                            for (const auto& band : intBands) row.push_back(band[idx]);
                        }
                        for (const auto& prefix : spectralChannelPrefixes) {
                            for (const auto& band : spectralBands[prefix]) row.push_back(band[idx]);
                        }

                        for (size_t s = 0; s < numStrataBuckets; ++s) {
                            if (cellEmpty) {
                                for (int k = 0; k < 6; ++k) row.push_back(kNA);
                                continue;
                            }
                            const std::vector<float>& bucketElev = StrataElevationBucket(cell, s);
                            std::vector<double> bucketElevD(bucketElev.begin(), bucketElev.end());
                            fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucketElevD, cell.totalReturns);
                            row.push_back(b.count);
                            row.push_back(b.proportion);
                            if (b.count > 0) {
                                row.push_back(b.mean); row.push_back(b.stddev); row.push_back(b.min); row.push_back(b.max);
                            } else {
                                for (int k = 0; k < 4; ++k) row.push_back(opts.noheightValue);
                            }
                        }
                        for (size_t s = 0; s < numIntStrataBuckets; ++s) {
                            if (cellEmpty) {
                                for (int k = 0; k < 6; ++k) row.push_back(kNA);
                                continue;
                            }
                            std::vector<double> bucketIntD(StrataIntensityBucket(cell, s).begin(), StrataIntensityBucket(cell, s).end());
                            fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucketIntD, cell.totalReturns);
                            row.push_back(b.count);
                            row.push_back(b.proportion);
                            if (b.count > 0) {
                                row.push_back(b.mean); row.push_back(b.stddev); row.push_back(b.min); row.push_back(b.max);
                            } else {
                                for (int k = 0; k < 4; ++k) row.push_back(opts.noheightValue);
                            }
                        }
                        if (opts.enableRgbStrata) {
                            for (const auto& prefix : spectralChannelPrefixes) {
                                const std::vector<std::vector<float>>* perPrefix = StrataSpectralValueBuckets(cell, prefix);
                                for (size_t s = 0; s < strata.size() + 1; ++s) {
                                    if (cellEmpty) {
                                        for (int k = 0; k < 4; ++k) row.push_back(kNA);
                                        continue;
                                    }
                                    std::vector<double> bucketValsD;
                                    if (perPrefix && s < perPrefix->size()) {
                                        const auto& bucketVals = (*perPrefix)[s];
                                        bucketValsD.assign(bucketVals.begin(), bucketVals.end());
                                    }
                                    fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucketValsD, bucketValsD.size());
                                    if (b.count > 0) {
                                        row.push_back(b.mean); row.push_back(b.stddev); row.push_back(b.min); row.push_back(b.max);
                                    } else {
                                        for (int k = 0; k < 4; ++k) row.push_back(opts.noheightValue);
                                    }
                                }
                            }
                        }
                        if (opts.enableExp) {
                            for (const auto& name : expNames) row.push_back(expBands[name][idx]);
                        }

                        tableWriter.WriteRow(row);
                    }
                }
                tableWriter.Close();
            }
        }

        return true;
    };

    // remember the tiles that fail, so the run's exit code can say so
    auto tileTask = [&](const fusion::batch::TileInfo& tile, const fusion::batch::PipelineJobOptions& opts) -> bool {
        bool isTileOk = computeTile(tile, opts);
        if (!isTileOk) {
            std::lock_guard<std::mutex> lock(failedTilesMutex);
            failedTiles.push_back(tile.name);
        }
        return isTileOk;
    };
    bool ok = pipeline.ExecutePipeline(tileTask);

    // the mosaic over the tiles, and the merged raster made from it
    bool isRasterExpected = !jobOpts.noRaster && !pipeline.GetGeneratedTileRasters().empty();
    std::filesystem::path vrtPath = outDir / "project_gridmetrics.vrt";
    if (isRasterExpected && !std::filesystem::exists(vrtPath)) {
        std::cerr << "Error: could not write " << vrtPath.string() << ".\n";
        ok = false;
    } else if (isRasterExpected && isMergeWanted) {
        std::filesystem::path mergedTif = outDir / "project_gridmetrics_merged.tif";
        std::cout << "[GridMetrics] Merging the tiles into one GeoTIFF: " << mergedTif << "...\n";
        std::string mergeError;
        if (!fusion::raster::MergeRasterFile(vrtPath, mergedTif, isCog, mergeError)) {
            std::cerr << "Error: " << mergeError << "\n";
            ok = false;
        }
    }
    if (!failedTiles.empty()) {
        std::sort(failedTiles.begin(), failedTiles.end());
        std::cerr << "Error: " << failedTiles.size() << " tile(s) failed:";
        for (const std::string& tileName : failedTiles) std::cerr << " " << tileName;
        std::cerr << "\n";
    }

    // describe the height rounding beside the tile rasters
    std::filesystem::path metaPath = outDir / "gridmetrics_meta.json";
    if (!fusion::metrics::WriteHeightRoundingMetadata(metaPath, heightRounding, "gridmetrics", commandLine, {outDir})) {
        std::cerr << "Warning: could not write " << metaPath.string() << ".\n";
    }

    if (ok && failedTiles.empty()) {
        fusion::batch::StatusMessenger::Instance().SendStatus("gridmetrics batch/tiled processing completed successfully.");
    } else {
        fusion::batch::StatusMessenger::Instance().SendStatus("gridmetrics batch/tiled processing encountered errors.");
    }

    // exit code 2: the run finished, but tiles are missing from its output
    size_t tileCount = fusion::batch::TileGridManager::GenerateTiles(gridSpec).size();
    if (!ok || failedTiles.size() == tileCount) return 1;
    return failedTiles.empty() ? 0 : 2;
}

// Ends a run over a folder of point files: lists the condition of every input
// file in input_files.csv, in the layout of docs/run_folder_format.md, and
// returns the exit code.
static int FinishFolderRun(const std::filesystem::path& outDir, int exitCode) {
    fusion::lidar::InputFileLog& inputLog = fusion::lidar::InputFileLog::Instance();
    std::filesystem::path csvPath = outDir / "input_files.csv";
    if (!inputLog.WriteCsv(csvPath)) {
        std::cerr << "Warning: could not write " << csvPath.string() << ".\n";
    }
    return inputLog.FinishRun(exitCode);
}

int main(int argc, char* argv[]) {
    fusion::cli::ArgumentParser parser("gridmetrics", "Computes comprehensive canopy elevation and intensity metrics grid from point clouds");
    parser.SetPositionalArgsUsage("<input.las/laz/raster or directory> [optional raster ground path]");
    parser.AddOption("ground", "Path to ground surface DEM raster (GeoTIFF, ENVI, IMG), or a directory of DTM tiles to mosaic on the fly");
    parser.AddOption("cellsize", "Output grid cell size in project units", "10.0");
    parser.AddOption("minht", "Minimum height above ground for canopy metrics calculation (in output vertical units, after /zmult and /zshift)", "2.0");
    parser.AddOption("heightcut", "Height cutoff threshold for canopy cover calculations (defaults to minht; in output vertical units)");
    parser.AddOption("outlier", "Trim elevation outliers outside min,max values in output vertical units (e.g. -5,150)");
    fusion::lidar::PointFilter::RegisterOptions(parser);
    fusion::cli::ZTransform::RegisterOptions(parser);
    fusion::cli::ZTransform::RegisterGroundOptions(parser);
    fusion::cli::CrsOptions::RegisterOptions(parser);
    parser.AddFlag("first", "Use only first returns for metric calculations");
    parser.AddFlag("all", "Use all returns for canopy cover and metric calculations");
    parser.AddFlag("nointensity", "Skip computing intensity metrics");
    parser.AddOption("strata", "Comma-separated height strata thresholds (e.g. 0.5,2.0,5.0,10.0,20.0)");
    parser.AddOption("intstrata", "Comma-separated intensity strata height thresholds");
    parser.AddFlag("strataraster", "With /strata or /intstrata, also append per-stratum bands (density_stratum_NN, stratum_NN_count/proportion/mean/stddev/min/max, intstratum_NN_...) to the multiband output, in single-file and batch mode");
    parser.AddFlag("rgbstrata", "With /rgb and /strata both set, also append a mean/stddev/min/max band set (and matching CSV columns) per selected spectral channel within each height-stratum bucket (<channel>_stratum_NN_*).");
    parser.AddOption("nodata", "Value for cells with zero returns at all: NA, or a number such as 0, -9999, or inf", "NA");
    parser.AddOption("noheight", "Value for height-dependent bands (ht_*, int_*) when a cell has returns but none clear the height cutoff: NA, or a number such as 0, -9999, or inf", "0");
    parser.AddOption("rgb", "Comma-separated spectral channels to compute a statistic bundle for: R, G, B, N, or all (every channel the input file's LAS point format actually carries)");
    parser.AddOption("voxelsize", "3D voxel resolution for voxel volume metrics (same units as the input)", "20.0");
    parser.AddFlag("exp", "Compute additional experimental metrics from RSForTools");
    parser.AddFlag("surfstats", "Compute surface_area_ratio and roughness bands from the per-cell elevation grid (see /surfstats-source)");
    parser.AddOption("surfstats-source", "Elevation source for /surfstats: max (typical CHM top-surface use) or mean (ground-DTM-style runs)", "max");
    parser.AddOption("outroot", "Base root name for output CSV summary metrics tables");
    parser.AddOption("outdir", "Output directory for rasters and CSV reports (also the batch/tiled mode output directory)", ".");
    parser.AddOption("output-mode", "Output raster mode: multiband or singleband", "multiband");
    parser.AddOption("output-table", "Write the full per-cell metrics table alongside the raster (path ending in .csv or .sqlite) -- omit to skip table output entirely");
    parser.AddFlag("noraster", "Skip writing the GeoTIFF raster(s) -- only valid together with /output-table, since a run must produce at least one output");
    parser.AddFlag("nodata-as-zero", "Raster input only: count missing-data pixels (NaN or the raster's NoData value) as zero-height returns instead of skipping them -- for canopy height models where missing pixels are bare ground, so cover and density include them");
    parser.AddFlag("profile", "Report high-resolution wall-clock timing breakdown across decompression, binning, metric computation, and I/O");
    parser.AddFlag("zexact", "Keep heights unrounded for the ht_* metrics. By default each height is set to the middle of its 2 cm (meters) or 1/16 ft (feet) step first, which moves no height by more than 1 cm, leaves ht_mode unchanged, and makes the metrics faster to compute");
    parser.AddOption("zunits", "Units of the output heights for rounding: m or ft. Default: the linear unit of the input's CRS. Needed when heights are not in that unit (for example NAIP-CHM centimeters converted with /zmult:0.01 are meters)");

    // Batch/tiled mode options (used when the positional input is a directory;
    // /extent and /gridorigin also apply in single-file mode).
    parser.AddOption("extent", "Project extent LLX,LLY,URX,URY, in the coordinate system the inputs are read in (the /outcrs system, or the one most input files declare). Batch/tiled mode default: the extent of the input files, snapped to the cell size; single-file mode fixes the output grid origin at (LLX, URY)");
    fusion::cli::GridOriginOptions::RegisterOptions(parser, false);
    parser.AddOption("tilesize", "Batch/tiled mode: tile width,height in project units", "1000,1000");
    parser.AddOption("buffer", "Batch/tiled mode: tile buffer distance", "50");
    parser.AddOption("threads", "Number of worker threads. Batch/tiled mode: input files (or tiles) processed at once. A single raster input: threads sharing the raster's pixels (and GDAL's decompression, unless GDAL_NUM_THREADS is set); the output does not depend on the thread count", "4");
    parser.AddOption("maxmem", "Batch/tiled mode: maximum output-grid memory in GB for file-parallel mode before falling back to tiled mode (0 = unlimited)", "32");
    parser.AddFlag("cog", "Write the GeoTIFF rasters (single, tile, and merged) as cloud-optimized GeoTIFFs, which add overviews for fast display and partial reading from cloud storage");
    fusion::cli::InputCheckOptions::RegisterOptions(parser);
    parser.AddFlag("vrt", "Batch/tiled mode: generate a GDAL Virtual Raster (.vrt) across tile rasters (on by default)");
    parser.AddFlag("merge", "Batch/tiled mode: merge the VRT into a single global GeoTIFF file");

    if (!parser.Parse(argc, argv)) {
        return 0;
    }

    fusion::cli::InputCheckOptions::Apply(parser);

    const auto& posArgs = parser.GetPositionalArgs();
    if (posArgs.empty()) {
        std::cerr << "Error: Input LAS/LAZ point cloud file or directory is required.\n";
        parser.PrintHelp();
        return 1;
    }

    if (parser.HasFlag("noraster") && !parser.WasExplicit("output-table")) {
        std::cerr << "Error: /noraster requires /output-table:<path> -- a run must produce at least one output.\n";
        return 1;
    }

    std::filesystem::path inputPath = posArgs[0];
    std::filesystem::path outDir = parser.GetOption("outdir").value_or(".");

    // the full command line, recorded in the metadata file written with the outputs
    std::string commandLine;
    for (int arg_i = 0; arg_i < argc; ++arg_i) {
        std::string arg = argv[arg_i];
        bool isQuoted = arg.find(' ') != std::string::npos;
        commandLine += (arg_i == 0 ? "" : " ") + (isQuoted ? "\"" + arg + "\"" : arg);
    }
    fusion::lidar::PointFilter pointFilter = fusion::lidar::PointFilter::FromParser(parser);
    fusion::cli::ZTransform zTransform = fusion::cli::ZTransform::FromParser(parser);
    fusion::cli::ZTransform groundTransform = fusion::cli::ZTransform::FromGroundParser(parser);

    // coordinate system options (/outcrs, /incrs, /dtmcrs, /noautoz)
    fusion::cli::CrsOptions crsOptions;
    std::string crsError;
    if (!fusion::cli::CrsOptions::FromParser(parser, crsOptions, crsError)) {
        std::cerr << "Error: " << crsError << "\n";
        return 1;
    }
    // A ground raster that was given but cannot be opened stops the run --
    // otherwise heights stay as raw elevations and, with /outlier, every
    // point can be dropped while the run still reports success.
    std::string groundPathStr = ResolveGroundPath(parser, posArgs);
    if (!groundPathStr.empty()) {
        fusion::raster::GDALRaster groundCheck;
        if (!groundCheck.Open(groundPathStr)) {
            std::cerr << "Error: could not open ground raster '" << groundPathStr << "'.\n";
            return 1;
        }
        groundCheck.Close();
    }
    // The height bands are named ht_* in every run; without a ground model
    // they hold the input Z values as read, so say so once.
    if (groundPathStr.empty()) {
        std::cout << "Note: no /ground given, so the ht_* bands hold the input Z values as read: "
                  << "elevations above the vertical datum for a point cloud, heights for a canopy height raster.\n";
    }

    // Raster input runs in tiled mode when it is a folder of rasters, or a
    // single raster or VRT given with /tilesize or /outcrs; a single raster
    // without either is processed whole, as before.
    bool nodataAsZero = parser.HasFlag("nodata-as-zero");
    bool isRasterFolder = DirectoryHoldsOnlyRasters(inputPath);
    bool isRasterFileTiled = std::filesystem::is_regular_file(inputPath) &&
                             IsRasterFileExtension(inputPath.extension().string()) &&
                             (parser.WasExplicit("tilesize") || crsOptions.HasOutCrs());
    if (isRasterFolder || isRasterFileTiled) {
        std::filesystem::create_directories(outDir);
        return RunBatchTiledMode(parser, inputPath, outDir, pointFilter, groundPathStr, true, nodataAsZero, commandLine);
    }
    if (std::filesystem::is_directory(inputPath)) {
        std::filesystem::create_directories(outDir);
        int folderExitCode = RunBatchTiledMode(parser, inputPath, outDir, pointFilter, groundPathStr, false, false, commandLine);
        return FinishFolderRun(outDir, folderExitCode);
    }

    double cellSize = std::stod(parser.GetOption("cellsize").value_or("10.0"));
    if (!(cellSize > 0.0) || !std::isfinite(cellSize)) {
        std::cerr << "Error: /cellsize must be a number greater than 0.\n";
        return 1;
    }
    fusion::cli::GridOriginOptions gridOrigin;
    std::string gridOriginError;
    if (!fusion::cli::GridOriginOptions::FromParser(parser, gridOrigin, gridOriginError)) {
        std::cerr << "Error: " << gridOriginError << "\n";
        return 1;
    }
    double minHt = std::stod(parser.GetOption("minht").value_or("2.0"));
    double heightCut = parser.GetOption("heightcut") ? std::stod(*parser.GetOption("heightcut")) : minHt;
    double voxelSize = std::stod(parser.GetOption("voxelsize").value_or("20.0"));
    bool enableExp = parser.HasFlag("exp");
    bool enableSurfStats = parser.HasFlag("surfstats");
    std::string surfStatsSource = parser.GetOption("surfstats-source").value_or("max");
    bool enableStrataRaster = parser.HasFlag("strataraster");

    fusion::metrics::SentinelPolicy sentinel;
    sentinel.nodata = fusion::metrics::ParseSentinelOption(parser.GetOption("nodata").value_or("NA"));
    sentinel.noheight = fusion::metrics::ParseSentinelOption(parser.GetOption("noheight").value_or("0"));
    fusion::metrics::RasterNoDataResolution rasterNoData = fusion::metrics::ResolveRasterNoData(
        sentinel, parser.WasExplicit("nodata"), parser.WasExplicit("noheight"));

    bool enableProfile = parser.HasFlag("profile");
    auto tProfileStart = std::chrono::steady_clock::now();
    double secReadDecomp = 0.0;
    double secBinning = 0.0;
    double secMetrics = 0.0;
    double secIO = 0.0;
    if (rasterNoData.conflict) {
        std::cerr << "Warning: /nodata and /noheight were both set to different, non-NA values -- "
                     "GDAL supports only one registered NoData value per raster. Using /nodata's value ("
                  << rasterNoData.value << ") as the file's registered NoData; /noheight's value will be "
                     "written as an ordinary, valid pixel, not flagged as NoData by the GeoTIFF header.\n";
    }
    std::string outputMode = parser.GetOption("output-mode").value_or("multiband");
    bool firstOnly = parser.HasFlag("first");
    bool noIntensity = parser.HasFlag("nointensity");

    double outlierMin = -99999.0, outlierMax = 99999.0;
    bool hasOutlier = false;
    if (auto outlierOpt = parser.GetOption("outlier")) {
        auto vals = ParseFloatList(*outlierOpt);
        if (vals.size() >= 2) {
            outlierMin = vals[0];
            outlierMax = vals[1];
            hasOutlier = true;
        }
    }

    std::vector<double> strata = parser.GetOption("strata") ? ParseFloatList(*parser.GetOption("strata")) : std::vector<double>{};
    std::vector<double> intStrata = parser.GetOption("intstrata") ? ParseFloatList(*parser.GetOption("intstrata")) : strata;

    std::filesystem::create_directories(outDir);

    fusion::raster::GDALRaster groundRaster;
    bool hasGround = false;
    if (!groundPathStr.empty() && groundRaster.Open(groundPathStr)) {
        hasGround = true;
        std::cout << "[GridMetrics] Loaded ground surface DEM: " << groundPathStr << "\n";
    }

    // threads for a single raster input: the pixel loop splits the grid's
    // cell columns among them, and GDAL decompresses blocks with the same
    // number unless GDAL_NUM_THREADS is already set
    int rasterThreads = 1;
    try {
        rasterThreads = std::max(1, std::stoi(parser.GetOption("threads").value_or("4")));
    } catch (const std::exception&) {
        std::cerr << "Error: /threads must be a whole number.\n";
        return 1;
    }
    if (rasterThreads > 1 && CPLGetConfigOption("GDAL_NUM_THREADS", nullptr) == nullptr) {
        CPLSetConfigOption("GDAL_NUM_THREADS", std::to_string(rasterThreads).c_str());
    }

    bool isRasterInput = false;
    fusion::raster::GDALRaster dsmRaster;
    std::string inExt = inputPath.extension().string();
    std::transform(inExt.begin(), inExt.end(), inExt.begin(), ::tolower);
    if (inExt == ".tif" || inExt == ".tiff" || inExt == ".vrt" || inExt == ".img" || inExt == ".asc" || inExt == ".dem") {
        if (dsmRaster.Open(inputPath)) {
            isRasterInput = true;
        }
    } else if (inExt != ".las" && inExt != ".laz") {
        if (dsmRaster.Open(inputPath)) {
            isRasterInput = true;
        }
    }

    double gridMinX = 0.0, gridMinY = 0.0, gridMaxX = 0.0, gridMaxY = 0.0;
    std::string gridProjectionWKT;
    std::vector<std::filesystem::path> inputFiles;
    fusion::lidar::MergedPointCloudReader lasReader;
    fusion::metrics::SpectralChannelSelection spectralSelection;

    if (isRasterInput) {
        const auto& dsmInfo = dsmRaster.GetInfo();
        std::cout << "[GridMetrics] Processing DSM Raster: " << inputPath.filename().string()
                  << " (" << dsmInfo.width << "x" << dsmInfo.height << " pixels, cell size "
                  << dsmInfo.pixelWidth << "x" << std::abs(dsmInfo.pixelHeight) << ")\n";
        gridMinX = dsmInfo.minX;
        gridMinY = dsmInfo.minY;
        gridMaxX = dsmInfo.maxX;
        gridMaxY = dsmInfo.maxY;
        gridProjectionWKT = dsmInfo.projectionWKT;
        noIntensity = true;
    } else {
        inputFiles = fusion::lidar::ResolveInputFiles(posArgs);
        if (inputFiles.empty()) {
            std::cerr << "Error: No valid .las, .laz, or raster files found from input arguments.\n";
            return 1;
        }

        std::string reprojectionMessage;
        if (!lasReader.Open(inputFiles, crsOptions.ToReprojection(), reprojectionMessage)) {
            std::cerr << "Error: Failed to open point cloud file(s)"
                      << (reprojectionMessage.empty() ? std::string() : ": " + reprojectionMessage) << ".\n";
            return 1;
        }
        if (!reprojectionMessage.empty()) {
            std::cerr << "Warning: " << reprojectionMessage << "\n";
        }
        if (crsOptions.HasOutCrs()) {
            std::cout << "[GridMetrics] Output coordinate system: " << crsOptions.outCrs.Name()
                      << " (" << crsOptions.outCrs.Codes() << "); points are converted to it as they are read.\n";
        }

        auto header = lasReader.GetHeader();
        std::cout << "[GridMetrics] Processing Point Cloud: " << (inputFiles.size() == 1 ? inputFiles[0].filename().string() : ("merged " + std::to_string(inputFiles.size()) + " files"))
                  << " (" << header.pointCount << " points)\n";
        gridMinX = header.minX;
        gridMinY = header.minY;
        gridMaxX = header.maxX;
        gridMaxY = header.maxY;
        gridProjectionWKT = fusion::crs::OutputWktFromLasHeader(header);

        if (auto rgbOpt = parser.GetOption("rgb")) {
            bool anyHasRGB = false;
            bool anyHasNIR = false;
            for (uint8_t fmt : lasReader.GetPointFormats()) {
                if (fusion::metrics::PointFormatHasRGB(fmt)) anyHasRGB = true;
                if (fusion::metrics::PointFormatHasNIR(fmt)) anyHasNIR = true;
            }
            spectralSelection = fusion::metrics::ParseSpectralChannelsForFlags(*rgbOpt, anyHasRGB, anyHasNIR);
            for (const auto& token : spectralSelection.unknownTokens) {
                std::cerr << "Warning: /rgb channel '" << token << "' is not available in any input file (first point format "
                          << static_cast<int>(header.pointFormat) << ") -- skipped.\n";
            }
        }
    }

    const fusion::cli::GridBounds alignedGrid = gridOrigin.ComputeGrid(gridMinX, gridMinY, gridMaxX, gridMaxY, cellSize);
    gridMinX = alignedGrid.minX;
    gridMinY = alignedGrid.minY;
    gridMaxX = alignedGrid.maxX;
    gridMaxY = alignedGrid.maxY;
    int cols = alignedGrid.cols;
    int rows = alignedGrid.rows;

    // Read only the part of the ground raster under the input (its extent
    // plus one cell size, and two ground cells, on every side) instead of
    // the whole file: a large ground model or a VRT of many ground tiles is
    // mostly outside one tile. A lookup outside that part reads its cell from
    // the file, so every value is the same as with the whole raster in
    // memory.
    // 1. decide whether the ground raster is in another CRS than the points
    fusion::cli::CrsOptions::GroundConversion groundConversion;
    if (hasGround) {

        // A. the CRS the points (or the pixels of a raster input) are in when they are read
        fusion::crs::CoordRef pointsCrs = crsOptions.outCrs;
        if (isRasterInput) {
            std::string rasterCrsProblem;
            if (!crsOptions.inCrs.IsEmpty()) {
                pointsCrs = crsOptions.inCrs;
            }else if (!gridProjectionWKT.empty()) {
                pointsCrs = fusion::crs::CoordRef::FromText(gridProjectionWKT, rasterCrsProblem);
            }
        }else{
            if (pointsCrs.IsEmpty()) {
                pointsCrs = crsOptions.inCrs;
            }
            if (pointsCrs.IsEmpty()) {
                std::string headerCrsProblem;
                pointsCrs = fusion::crs::CrsFromLasHeader(lasReader.GetHeader(), headerCrsProblem);
            }
        }

        // B. compare it with the raster's CRS
        groundConversion = crsOptions.PrepareGroundConversion(pointsCrs, groundRaster.GetInfo().projectionWKT);
        if (!groundConversion.error.empty()) {
            std::cerr << "Error: " << groundConversion.error << "\n";
            return 1;
        }
        if (!groundConversion.warning.empty()) {
            std::cerr << "Warning: " << groundConversion.warning << "\n";
        }
    }

    // 2. the part of the ground raster to hold in memory, in the raster's own coordinates
    double groundWindowMinX = gridMinX - cellSize;
    double groundWindowMinY = gridMinY - cellSize;
    double groundWindowMaxX = gridMaxX + cellSize;
    double groundWindowMaxY = gridMaxY + cellSize;
    if (groundConversion.IsActive()) {
        double convertedMinX = 0.0, convertedMinY = 0.0, convertedMaxX = 0.0, convertedMaxY = 0.0;
        bool is_extent_converted = groundConversion.pointsToGround->TransformExtent(
            groundWindowMinX, groundWindowMinY, groundWindowMaxX, groundWindowMaxY
            , convertedMinX, convertedMinY, convertedMaxX, convertedMaxY);
        if (!is_extent_converted) {
            std::cerr << "Error: the extent of the points could not be converted to the ground raster's CRS.\n";
            return 1;
        }
        // one ground cell of margin, since the converted box is a bound and not exact
        double groundMargin = std::abs(groundRaster.GetInfo().pixelWidth) * 2.0;
        groundWindowMinX = convertedMinX - groundMargin;
        groundWindowMinY = convertedMinY - groundMargin;
        groundWindowMaxX = convertedMaxX + groundMargin;
        groundWindowMaxY = convertedMaxY + groundMargin;
    }

    // 3. read that part of the ground raster
    if (hasGround) {
        bool isWindowSet = groundRaster.SetCacheWindowForExtent(
            groundWindowMinX, groundWindowMinY, groundWindowMaxX, groundWindowMaxY);
        if (isWindowSet) {
            auto groundWindow = groundRaster.GetCacheWindow();
            std::cout << "[GridMetrics] Reading " << groundWindow.width << " x " << groundWindow.height
                      << " of the ground raster's " << groundRaster.GetWidth() << " x " << groundRaster.GetHeight()
                      << " cells (the part under the input).\n";
        }
    }

    // ground lookups read the ground raster's in-memory band directly
    // (same values as GetElevation(), see BilinearSampler)
    fusion::raster::BilinearSampler groundSampler(groundRaster);
    if (groundConversion.IsActive()) {
        groundSampler.SetPointConversion(groundConversion.pointsToGround, groundConversion.valueFactor);
    }

    // Height rounding for the ht_* metrics (see HeightRounding.h): units
    // from /zunits or the CRS (the input's, else the ground raster's), off
    // with /zexact. Fall back to CrsFromLasHeader when gridProjectionWKT is
    // empty so GeoKey VLR 34735 files match WKT files and pipeline clips.
    std::string roundingWKT = gridProjectionWKT;
    if (roundingWKT.empty() && !isRasterInput) {
        std::string crsProblem;
        fusion::crs::CoordRef headerCrs = fusion::crs::CrsFromLasHeader(lasReader.GetHeader(), crsProblem);
        if (!headerCrs.IsEmpty()) {
            roundingWKT = headerCrs.WKT();
        }
    }
    if (roundingWKT.empty() && hasGround) {
        roundingWKT = groundRaster.GetInfo().projectionWKT;
    }
    fusion::metrics::HeightRounding heightRounding;
    std::string roundingError;
    if (!fusion::metrics::ResolveHeightRounding(parser.HasFlag("zexact"), parser.GetOption("zunits").value_or(""),
                                                roundingWKT, heightRounding, roundingError)) {
        std::cerr << "Error: " << roundingError << "\n";
        return 1;
    }
    if (heightRounding.isEnabled) {
        std::cout << "[GridMetrics] Rounding heights to 1/" << heightRounding.multiplier << " " << heightRounding.units
                  << " for the ht_* metrics (units from " << heightRounding.unitsSource << "; /zexact turns this off).\n";
    } else {
        std::cout << "[GridMetrics] Heights are not rounded: " << heightRounding.disabledReason << ".\n";
    }

    bool enableRgbStrata = parser.HasFlag("rgbstrata");
    if (enableRgbStrata && (strata.empty() || spectralSelection.channels.empty())) {
        std::cerr << "Warning: /rgbstrata requires both /strata and /rgb to be set -- ignored.\n";
        enableRgbStrata = false;
    }

    size_t numStrataBuckets = strata.empty() ? 0 : strata.size() + 1;
    size_t numIntStrataBuckets = (intStrata.empty() || noIntensity) ? 0 : intStrata.size() + 1;

    // Prepare metric output arrays. Every band defaults to the resolved
    // /nodata value -- a cell that never enters any of the branches below
    // (cell.totalReturns == 0) simply keeps this default, satisfying the
    // "zero total points -> nodata everywhere, including counts and
    // density" rule without extra code at each band.
    size_t numCells = cols * rows;
    float ND = sentinel.nodata.value;
    std::vector<float> bandCover(numCells, ND), bandDensity(numCells, ND);

    // item 8: per-return-number counts (r1count..r9count) and cover-variant
    // bands, all computed directly from the unfiltered return set -- so
    // they follow the /nodata-when-cell-empty rule only, never /noheight.
    std::vector<std::vector<float>> returnNumberBands(9, std::vector<float>(numCells, ND));
    std::vector<float> bandAllCover(numCells, ND), bandAfCover(numCells, ND);
    std::vector<float> bandAllAboveMean(numCells, ND), bandAllAboveMode(numCells, ND);
    std::vector<float> bandAfAboveMean(numCells, ND), bandAfAboveMode(numCells, ND);

    // Full elevation/intensity statistic bundle (item 5) -- one band per
    // PointStatBundle column, keyed by the same column-name list used for
    // both the raster bandDefs and the CSV header so they can't drift out
    // of sync. elevProfileArea is the one legacy column PointStatBundle
    // doesn't cover (it needs the full percentile curve, not a single
    // value-vector reduction).
    std::vector<std::string> elevColNames = fusion::metrics::PointStatBundleColumnNames("ht_");
    std::vector<std::string> intColNames = fusion::metrics::PointStatBundleColumnNames("int_");
    std::vector<std::vector<float>> elevBands(elevColNames.size(), std::vector<float>(numCells, ND));
    std::vector<std::vector<float>> intBands(intColNames.size(), std::vector<float>(numCells, ND));
    std::vector<float> elevProfileArea(numCells, ND);

    // Raw (pre-sentinel-substitution) top-of-cell elevation, used only to
    // feed /surfstats -- kept separate from the ht_max/ht_mean bands
    // above so ComputeSurfaceStatsGrid's single-noData-value contract isn't
    // confused by two different sentinel values (nodata for an empty cell,
    // noheight for a below-cutoff one) both possibly appearing in the same
    // array. kSurfNoValue is a private, reliably `==`-comparable marker
    // (unlike NaN, which policy.nodata.value may well be) never exposed in
    // final output.
    constexpr float kSurfNoValue = -3.0e38f;
    std::vector<float> surfSourceMax(enableSurfStats ? numCells : 0, kSurfNoValue);
    std::vector<float> surfSourceMean(enableSurfStats ? numCells : 0, kSurfNoValue);

    // /rgb: (item 7) -- same call shape as ht_/int_ above, looped over
    // the selected channel list instead of called once. Keyed by prefix
    // ("red","green","blue","nir") since a run may select any subset.
    std::vector<std::string> spectralChannelPrefixes;
    std::map<std::string, std::vector<std::string>> spectralColNames;
    std::map<std::string, std::vector<std::vector<float>>> spectralBands;
    for (const auto& spec : spectralSelection.channels) {
        spectralChannelPrefixes.push_back(spec.prefix);
        auto colNames = fusion::metrics::PointStatBundleColumnNames(spec.prefix + "_");
        spectralBands[spec.prefix] = std::vector<std::vector<float>>(colNames.size(), std::vector<float>(numCells, ND));
        spectralColNames[spec.prefix] = std::move(colNames);
    }

    // Experimental metrics bands setup
    std::vector<std::string> expNames;
    std::map<std::string, std::vector<float>> expBands;
    if (enableExp) {
        expNames = fusion::metrics::GetExperimentalMetricsNames();
        for (const auto& name : expNames) {
            expBands[name] = std::vector<float>(numCells, ND);
        }
    }
    std::vector<float> surfStatsAreaRatio, surfStatsRoughness;
    StrataRasterBands strataRasterBands;
    std::vector<std::string> rgbStrataChannelPrefixes;
    std::map<std::string, std::vector<std::vector<float>>> rgbStrataBands;

    // per-cell accumulators of the returns that land in each cell
    std::vector<CellAccumulator> grid;

    // Computes every band of one cell from its accumulated returns, then
    // frees the cell's per-height lists. Raster input calls this for each row
    // of cells as soon as the DSM has been read past it (banded metrics), so
    // only about one row of cells' heights is held at a time; every other
    // cell is computed in the final pass after binning.
    std::vector<char> isCellMetricsDone(static_cast<size_t>(cols) * rows, 0);
    auto computeCellMetrics = [&](size_t i) {
        auto& cell = grid[i];
        if (cell.totalReturns == 0) {
            // Nothing landed in this cell at all -- every band above
            // already defaults to /nodata, so there's nothing further to do.
            return;
        }

        if (!cell.elevations.empty()) {
            // rounded heights are put in order by counting and go straight to
            // the statistics; unrounded heights are sorted first
            fusion::metrics::PointStatBundle bundle;
            if (heightRounding.isEnabled) {
                fusion::metrics::SortRoundedHeights(cell.elevations, heightRounding.multiplier);
                bundle = fusion::metrics::ComputePointStatBundleFromSorted(cell.elevations);
            } else {
                bundle = fusion::metrics::ComputePointStatBundle(cell.elevations);
            }
            std::vector<float> vals = fusion::metrics::PointStatBundleAsVector(bundle);
            for (size_t k = 0; k < vals.size(); ++k) {
                elevBands[k][i] = vals[k];
            }
            elevProfileArea[i] = fusion::metrics::ComputeProfileArea(bundle);

            if (enableSurfStats) {
                surfSourceMax[i] = bundle.max;
                surfSourceMean[i] = bundle.mean;
            }

            // item 8 cover-variant support: how many of this cell's
            // height-filtered elevations (the only per-point elevations
            // retained) clear the cell's own mean/mode.
            for (float v : cell.elevations) {
                if (v > bundle.mean) cell.returnsAboveMean++;
                if (v > bundle.mode) cell.returnsAboveMode++;
            }
        } else {
            // Points landed in this cell, but none cleared /minht -- every
            // ht_* band is a real "no canopy height data" answer, not a
            // "nothing here" one, so it gets /noheight rather than /nodata.
            float NH = sentinel.noheight.value;
            for (auto& band : elevBands) {
                band[i] = NH;
            }
            elevProfileArea[i] = NH;
        }

        int denom = firstOnly ? cell.firstReturns : cell.totalReturns;
        if (denom > 0) {
            bandCover[i] = static_cast<float>(100.0 * cell.returnsAboveHeightCut / denom);
        }
        bandDensity[i] = static_cast<float>(cell.totalReturns / (cellSize * cellSize));

        for (size_t rn = 0; rn < returnNumberBands.size(); ++rn) {
            returnNumberBands[rn][i] = static_cast<float>(cell.returnNumberCounts[rn]);
        }
        bandAllCover[i] = static_cast<float>(100.0 * cell.returnsAboveHeightCut / cell.totalReturns);
        if (cell.firstReturns > 0) {
            bandAfCover[i] = static_cast<float>(100.0 * cell.returnsAboveHeightCut / cell.firstReturns);
        }
        bandAllAboveMean[i] = static_cast<float>(100.0 * cell.returnsAboveMean / cell.totalReturns);
        bandAllAboveMode[i] = static_cast<float>(100.0 * cell.returnsAboveMode / cell.totalReturns);
        if (cell.firstReturns > 0) {
            bandAfAboveMean[i] = static_cast<float>(100.0 * cell.returnsAboveMean / cell.firstReturns);
            bandAfAboveMode[i] = static_cast<float>(100.0 * cell.returnsAboveMode / cell.firstReturns);
        }

        if (!noIntensity) {
            if (!cell.intensities.empty()) {
                fusion::metrics::PointStatBundle intBundle = fusion::metrics::ComputePointStatBundle(cell.intensities);
                std::vector<float> intVals = fusion::metrics::PointStatBundleAsVector(intBundle);
                for (size_t k = 0; k < intVals.size(); ++k) {
                    intBands[k][i] = intVals[k];
                }
            } else {
                float NH = sentinel.noheight.value;
                for (auto& band : intBands) {
                    band[i] = NH;
                }
            }
        }

        for (const auto& prefix : spectralChannelPrefixes) {
            const std::vector<float>* vals_ptr = SpectralValueBucket(cell, prefix);
            // .at(): every prefix was added above; a lookup that cannot insert
            // is safe when several threads compute cells at once
            auto& bands = spectralBands.at(prefix);
            if (vals_ptr && !vals_ptr->empty()) {
                fusion::metrics::PointStatBundle bundle = fusion::metrics::ComputePointStatBundle(*vals_ptr);
                std::vector<float> vals = fusion::metrics::PointStatBundleAsVector(bundle);
                for (size_t k = 0; k < vals.size(); ++k) {
                    bands[k][i] = vals[k];
                }
            } else {
                float NH = sentinel.noheight.value;
                for (auto& band : bands) {
                    band[i] = NH;
                }
            }
        }

        if (enableExp && !cell.cellPoints.empty()) {
            fusion::metrics::ExperimentalMetricsOptions opts;
            opts.minHt = minHt;
            opts.cellSize = cellSize;
            opts.voxelSize = voxelSize;
            auto expRes = fusion::metrics::ComputeExperimentalMetrics(cell.cellPoints, opts);
            auto expMap = fusion::metrics::GetExperimentalMetricsAsMap(expRes);
            for (const auto& name : expNames) {
                expBands.at(name)[i] = static_cast<float>(expMap[name]);
            }
        }

        // free this cell's per-height lists now that its metrics are computed
        std::vector<float>().swap(cell.elevations);
        std::vector<float>().swap(cell.intensities);
        decltype(cell.cellPoints)().swap(cell.cellPoints);
        isCellMetricsDone[i] = 1;
    };

    {
        grid.resize(cols * rows);
        if (isRasterInput) {
        const auto& dsmInfo = dsmRaster.GetInfo();
        int blockSizeRows = 512;
        std::vector<float> dsmBlock;

        // 1. the cell column of every DSM column and the cell row of every
        //    DSM row, worked out once with the same arithmetic as a per-pixel
        //    lookup (-1: outside the grid)
        std::vector<double> dsmColX(static_cast<size_t>(dsmInfo.width));
        std::vector<int> cellColOfDsmCol(static_cast<size_t>(dsmInfo.width), -1);
        for (int dsmCol = 0; dsmCol < dsmInfo.width; ++dsmCol) {
            double x = fusion::raster::PixelCentreX(dsmInfo, dsmCol);
            int col = static_cast<int>(std::floor((x - gridMinX) / cellSize));
            const double eps = 1e-9 * cellSize;
            if (col == -1 && x >= gridMinX - eps) col = 0;
            if (col == cols && x <= gridMaxX + eps) col = cols - 1;
            dsmColX[dsmCol] = x;
            if (col >= 0 && col < cols) cellColOfDsmCol[dsmCol] = col;
        }
        std::vector<double> dsmRowY(static_cast<size_t>(dsmInfo.height));
        std::vector<int> cellRowOfDsmRow(static_cast<size_t>(dsmInfo.height), -1);
        for (int dsmRow = 0; dsmRow < dsmInfo.height; ++dsmRow) {
            double y = fusion::raster::PixelCentreY(dsmInfo, dsmRow);
            int row = static_cast<int>(std::floor((gridMaxY - y) / cellSize));
            const double eps = 1e-9 * cellSize;
            if (row == -1 && y <= gridMaxY + eps) row = 0;
            if (row == rows && y >= gridMinY - eps) row = rows - 1;
            dsmRowY[dsmRow] = y;
            if (row >= 0 && row < rows) cellRowOfDsmRow[dsmRow] = row;
        }

        // 2. threads: the ground band must already be in memory, since a
        //    lookup that has to load it is not safe from several threads
        int numThreads = rasterThreads;
        if (hasGround && groundRaster.GetCachedBandData(1) == nullptr) {
            numThreads = 1;
        }
        numThreads = std::min(numThreads, cols);

        // 3. chunks of whole cell columns; a thread takes one chunk at a
        //    time, so every cell gets its pixels from one thread, in the
        //    raster's row order, and the output does not depend on the
        //    number of threads
        int numChunks = numThreads == 1 ? 1 : std::min(cols, numThreads * 4);
        std::vector<int> chunkCellColStart(static_cast<size_t>(numChunks) + 1);
        for (int chunk = 0; chunk <= numChunks; ++chunk) {
            chunkCellColStart[chunk] = static_cast<int>((static_cast<long long>(cols) * chunk) / numChunks);
        }

        // DSM columns of each chunk (cell columns grow with DSM columns, so
        // each chunk's DSM columns are one run)
        std::vector<int> chunkDsmColBegin(static_cast<size_t>(numChunks), 0);
        std::vector<int> chunkDsmColEnd(static_cast<size_t>(numChunks), 0);
        {
            int chunk = 0;
            bool isChunkStarted = false;
            for (int dsmCol = 0; dsmCol < dsmInfo.width; ++dsmCol) {
                int cellCol = cellColOfDsmCol[dsmCol];
                if (cellCol < 0) continue;
                while (cellCol >= chunkCellColStart[chunk + 1]) {
                    ++chunk;
                    isChunkStarted = false;
                }
                if (!isChunkStarted) {
                    chunkDsmColBegin[chunk] = dsmCol;
                    isChunkStarted = true;
                }
                chunkDsmColEnd[chunk] = dsmCol + 1;
            }
        }

        // 4. one ground sampler per thread (each holds the terms of its current row)
        std::vector<fusion::raster::GridBilinearSampler> groundSamplers;
        groundSamplers.reserve(static_cast<size_t>(numThreads));
        for (int thread_i = 0; thread_i < numThreads; ++thread_i) {
            groundSamplers.emplace_back(groundRaster, dsmInfo);
            if (groundConversion.IsActive()) {
                groundSamplers.back().SetPointConversion(groundConversion.pointsToGround, groundConversion.valueFactor);
            }
        }
        if (numThreads > 1) {
            std::cout << "[GridMetrics] Using " << numThreads << " threads for the raster's pixels.\n";
        }

        // banded metrics: each row of cells is computed as soon as the DSM
        // has been read past it, and its heights are freed
        int nextCellRowToCompute = 0;
        const bool hasDsmNoData = dsmInfo.hasNoData;
        const float dsmNoData = static_cast<float>(dsmInfo.noDataValue);
        const size_t dsmWidth = static_cast<size_t>(dsmInfo.width);

        for (int rowStart = 0; rowStart < dsmInfo.height; rowStart += blockSizeRows) {
            int currentBlockRows = std::min(blockSizeRows, dsmInfo.height - rowStart);
            auto tRead0 = std::chrono::steady_clock::now();
            if (!dsmRaster.ReadBandWindow(1, 0, rowStart, dsmInfo.width, currentBlockRows, dsmBlock)) {
                std::cerr << "Error: Failed to read DSM raster window at row " << rowStart << "\n";
                return 1;
            }
            auto tRead1 = std::chrono::steady_clock::now();
            secReadDecomp += std::chrono::duration<double>(tRead1 - tRead0).count();

            // the rows of cells the DSM has been read past once this block is binned
            int rLast = rowStart + currentBlockRows - 1;
            int numCompletedCellRows = rows;
            if (rLast + 1 < dsmInfo.height) {
                double yNext = fusion::raster::PixelCentreY(dsmInfo, rLast + 1);
                double cellRowsAbove = (gridMaxY - yNext) / cellSize;
                numCompletedCellRows = cellRowsAbove > 0.0 ? std::min(rows, static_cast<int>(cellRowsAbove)) : 0;
            }

            // A. bin one chunk's pixels of this block, then compute its finished cells
            auto binChunk = [&](int chunk, fusion::raster::GridBilinearSampler& gridGroundSampler, double& secChunkMetrics) {
                int dsmColBegin = chunkDsmColBegin[chunk];
                int dsmColEnd = chunkDsmColEnd[chunk];
                for (int br = 0; br < currentBlockRows; ++br) {
                    int rGlobal = rowStart + br;
                    int row = cellRowOfDsmRow[rGlobal];
                    if (row < 0 || dsmColBegin >= dsmColEnd) continue;
                    double y = dsmRowY[rGlobal];
                    if (hasGround) {
                        gridGroundSampler.SetRow(rGlobal);
                    }
                    const float* dsmRowValues = dsmBlock.data() + static_cast<size_t>(br) * dsmWidth;
                    CellAccumulator* cellRow = grid.data() + static_cast<size_t>(row) * cols;
                    for (int cGlobal = dsmColBegin; cGlobal < dsmColEnd; ++cGlobal) {
                        float val = dsmRowValues[cGlobal];

                        bool isZeroFill = false;
                        if ((hasDsmNoData && val == dsmNoData) || std::isnan(val)) {
                            if (!nodataAsZero) {
                                continue;
                            }
                            // /nodata-as-zero: a missing pixel is a zero-height return
                            val = 0.0f;
                            isZeroFill = true;
                        }

                        double elevation = val;
                        if (hasGround && !isZeroFill) {
                            auto gz = gridGroundSampler.Sample(cGlobal);
                            if (!gz) {
                                continue;
                            }
                            elevation -= groundTransform.Apply(*gz);
                        }
                        elevation = zTransform.Apply(elevation);

                        auto& cell = cellRow[cellColOfDsmCol[cGlobal]];
                        cell.totalReturns++;
                        cell.firstReturns++;
                        cell.returnNumberCounts[0]++;

                        if (hasOutlier && (elevation < outlierMin || elevation > outlierMax)) {
                            continue;
                        }

                        if (enableExp) {
                            cell.cellPoints.push_back({dsmColX[cGlobal], y, elevation});
                        }

                        if (elevation >= 0.0) {
                            cell.returnsAboveGround++;
                        }

                        if (elevation >= heightCut) {
                            cell.returnsAboveHeightCut++;
                        }

                        if (!strata.empty()) {
                            size_t sIdx = fusion::metrics::AssignStratumIndex(elevation, strata);
                            auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                            extras.strataElevations[sIdx].push_back(static_cast<float>(elevation));
                        }

                        if (elevation >= minHt) {
                            cell.returnsAboveMinHt++;
                            cell.elevations.push_back(heightRounding.Round(elevation));
                        }
                    }
                }

                // compute this chunk's cells in every row the DSM has now
                // been read past, and free their heights
                auto tChunkMetrics0 = std::chrono::steady_clock::now();
                for (int cellRowIdx = nextCellRowToCompute; cellRowIdx < numCompletedCellRows; ++cellRowIdx) {
                    for (int cellCol = chunkCellColStart[chunk]; cellCol < chunkCellColStart[chunk + 1]; ++cellCol) {
                        computeCellMetrics(static_cast<size_t>(cellRowIdx) * cols + cellCol);
                    }
                }
                auto tChunkMetrics1 = std::chrono::steady_clock::now();
                secChunkMetrics += std::chrono::duration<double>(tChunkMetrics1 - tChunkMetrics0).count();
            };

            // B. run the chunks on the threads, each thread taking the next unclaimed chunk
            auto tBin0 = std::chrono::steady_clock::now();
            std::atomic<int> nextChunk{0};
            std::vector<double> secThreadMetrics(static_cast<size_t>(numThreads), 0.0);
            std::vector<std::exception_ptr> threadErrors(static_cast<size_t>(numThreads));
            auto runChunks = [&](int thread_i) {
                try {
                    for (int chunk = nextChunk.fetch_add(1); chunk < numChunks; chunk = nextChunk.fetch_add(1)) {
                        binChunk(chunk, groundSamplers[thread_i], secThreadMetrics[thread_i]);
                    }
                } catch (...) {
                    threadErrors[thread_i] = std::current_exception();
                }
            };
            std::vector<std::thread> workers;
            for (int thread_i = 1; thread_i < numThreads; ++thread_i) {
                workers.emplace_back(runChunks, thread_i);
            }
            runChunks(0);
            for (auto& worker : workers) {
                worker.join();
            }
            for (const auto& threadError : threadErrors) {
                if (threadError) {
                    std::rethrow_exception(threadError);
                }
            }
            nextCellRowToCompute = std::max(nextCellRowToCompute, numCompletedCellRows);
            auto tBin1 = std::chrono::steady_clock::now();

            // C. profile: the metric share of this block's elapsed time is
            //    the threads' mean metric time; the rest is binning
            double secBlockMetrics = 0.0;
            for (double secThread : secThreadMetrics) {
                secBlockMetrics += secThread;
            }
            secBlockMetrics /= numThreads;
            secBinning += std::chrono::duration<double>(tBin1 - tBin0).count() - secBlockMetrics;
            secMetrics += secBlockMetrics;
        }
        dsmRaster.Close();
    } else {
        if (enableProfile) {
            constexpr size_t kBatchSize = 8192;
            std::vector<fusion::lidar::PointRecord> batch;
            std::vector<uint8_t> batchFormats;
            batch.reserve(kBatchSize);
            batchFormats.reserve(kBatchSize);
            while (true) {
                auto tRead0 = std::chrono::steady_clock::now();
                batch.clear();
                batchFormats.clear();
                fusion::lidar::PointRecord pt;
                while (batch.size() < kBatchSize && lasReader.ReadNextPoint(pt)) {
                    batch.push_back(pt);
                    batchFormats.push_back(lasReader.GetCurrentPointFormat());
                }
                auto tRead1 = std::chrono::steady_clock::now();
                secReadDecomp += std::chrono::duration<double>(tRead1 - tRead0).count();

                if (batch.empty()) break;

                auto tBin0 = std::chrono::steady_clock::now();
                for (size_t bi = 0; bi < batch.size(); ++bi) {
                    const auto& p = batch[bi];
                    const uint8_t ptFmt = batchFormats[bi];
                    const bool ptHasRGB = fusion::metrics::PointFormatHasRGB(ptFmt);
                    const bool ptHasNIR = fusion::metrics::PointFormatHasNIR(ptFmt);
                    if (!pointFilter.Keep(p)) continue;
                    if (firstOnly && p.returnNumber != 1) continue;

                    int col = 0;
                    int row = 0;
                    if (fusion::cli::PointToGridCell(p.x, p.y, alignedGrid, cellSize, col, row)) {
                        double elevation = p.z;
                        if (hasGround) {
                            auto gz = groundSampler.Sample(p.x, p.y);
                            if (!gz) continue;
                            elevation -= groundTransform.Apply(*gz);
                        }
                        elevation = zTransform.Apply(elevation);

                        auto& cell = grid[row * cols + col];
                        cell.totalReturns++;
                        if (p.returnNumber == 1) cell.firstReturns++;
                        {
                            int rnIdx = (p.returnNumber >= 1 && p.returnNumber <= 8) ? (p.returnNumber - 1) : 8;
                            cell.returnNumberCounts[rnIdx]++;
                        }

                        if (hasOutlier && (elevation < outlierMin || elevation > outlierMax)) continue;
                        if (enableExp) cell.cellPoints.push_back({p.x, p.y, elevation});
                        if (elevation >= 0.0) cell.returnsAboveGround++;
                        if (elevation >= heightCut) cell.returnsAboveHeightCut++;

                        if (!strata.empty()) {
                            size_t sIdx = fusion::metrics::AssignStratumIndex(elevation, strata);
                            auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                            extras.strataElevations[sIdx].push_back(static_cast<float>(elevation));
                            if (enableRgbStrata) {
                                for (const auto& spec : spectralSelection.channels) {
                                    if (!(spec.token == "N" ? ptHasNIR : ptHasRGB)) continue;
                                    auto& perPrefix = extras.strataSpectralValues[spec.prefix];
                                    if (perPrefix.size() != numStrataBuckets) perPrefix.resize(numStrataBuckets);
                                    perPrefix[sIdx].push_back(static_cast<float>(p.*(spec.field)));
                                }
                            }
                        }

                        if (!noIntensity && !intStrata.empty()) {
                            size_t sIdx = fusion::metrics::AssignStratumIndex(elevation, intStrata);
                            auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                            extras.strataIntensities[sIdx].push_back(static_cast<float>(p.intensity));
                        }

                        if (elevation >= minHt) {
                            cell.returnsAboveMinHt++;
                            cell.elevations.push_back(heightRounding.Round(elevation));
                            if (!noIntensity) cell.intensities.push_back(static_cast<float>(p.intensity));
                            if (!spectralSelection.channels.empty()) {
                                auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                                for (const auto& spec : spectralSelection.channels) {
                                    if (!(spec.token == "N" ? ptHasNIR : ptHasRGB)) continue;
                                    extras.spectralValues[spec.prefix].push_back(static_cast<float>(p.*(spec.field)));
                                }
                            }
                        }
                    }
                }
                auto tBin1 = std::chrono::steady_clock::now();
                secBinning += std::chrono::duration<double>(tBin1 - tBin0).count();
            }
        } else {
            fusion::lidar::PointRecord pt;
            while (lasReader.ReadNextPoint(pt)) {
                const uint8_t ptFmt = lasReader.GetCurrentPointFormat();
                const bool ptHasRGB = fusion::metrics::PointFormatHasRGB(ptFmt);
                const bool ptHasNIR = fusion::metrics::PointFormatHasNIR(ptFmt);
                if (!pointFilter.Keep(pt)) {
                    continue;
                }

                if (firstOnly && pt.returnNumber != 1) {
                    continue;
                }

                int col = 0;
                int row = 0;
                if (fusion::cli::PointToGridCell(pt.x, pt.y, alignedGrid, cellSize, col, row)) {
                    double elevation = pt.z;
                    if (hasGround) {
                        auto gz = groundSampler.Sample(pt.x, pt.y);
                        if (!gz) {
                            continue;
                        }
                        elevation -= groundTransform.Apply(*gz);
                    }
                    elevation = zTransform.Apply(elevation);

                    auto& cell = grid[row * cols + col];
                    cell.totalReturns++;
                    if (pt.returnNumber == 1) cell.firstReturns++;
                    {
                        int rnIdx = (pt.returnNumber >= 1 && pt.returnNumber <= 8) ? (pt.returnNumber - 1) : 8;
                        cell.returnNumberCounts[rnIdx]++;
                    }

                    if (hasOutlier && (elevation < outlierMin || elevation > outlierMax)) {
                        continue;
                    }

                    if (enableExp) {
                        cell.cellPoints.push_back({pt.x, pt.y, elevation});
                    }

                    if (elevation >= 0.0) {
                        cell.returnsAboveGround++;
                    }

                    if (elevation >= heightCut) {
                        cell.returnsAboveHeightCut++;
                    }

                    if (!strata.empty()) {
                        size_t sIdx = fusion::metrics::AssignStratumIndex(elevation, strata);
                        auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                        extras.strataElevations[sIdx].push_back(static_cast<float>(elevation));
                        if (enableRgbStrata) {
                            for (const auto& spec : spectralSelection.channels) {
                                if (!(spec.token == "N" ? ptHasNIR : ptHasRGB)) continue;
                                auto& perPrefix = extras.strataSpectralValues[spec.prefix];
                                if (perPrefix.size() != numStrataBuckets) {
                                    perPrefix.resize(numStrataBuckets);
                                }
                                perPrefix[sIdx].push_back(static_cast<float>(pt.*(spec.field)));
                            }
                        }
                    }

                    if (!noIntensity && !intStrata.empty()) {
                        size_t sIdx = fusion::metrics::AssignStratumIndex(elevation, intStrata);
                        auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                        extras.strataIntensities[sIdx].push_back(static_cast<float>(pt.intensity));
                    }

                    if (elevation >= minHt) {
                        cell.returnsAboveMinHt++;
                        cell.elevations.push_back(heightRounding.Round(elevation));
                        if (!noIntensity) {
                            cell.intensities.push_back(static_cast<float>(pt.intensity));
                        }
                        if (!spectralSelection.channels.empty()) {
                            auto& extras = cell.EnsureExtras(numStrataBuckets, numIntStrataBuckets);
                            for (const auto& spec : spectralSelection.channels) {
                                if (!(spec.token == "N" ? ptHasNIR : ptHasRGB)) continue;
                                extras.spectralValues[spec.prefix].push_back(static_cast<float>(pt.*(spec.field)));
                            }
                        }
                    }
                }
            }
        }
        lasReader.Close();
    }
    }

    auto tMetrics0 = std::chrono::steady_clock::now();

    {
    for (size_t i = 0; i < numCells; ++i) {
        if (!isCellMetricsDone[i]) {
            computeCellMetrics(i);
        }
    }

    // /surfstats: derive surface_area_ratio/roughness from the per-cell
    // elevation grid gridmetrics already holds in memory (surfSourceMax or
    // surfSourceMean) -- no second raster round-trip. surface_area_ratio
    // and roughness are never subject to /noheight (Shared groundwork C) --
    // a cell without a computed top-surface elevation (whether because it's
    // fully empty or because no points cleared /minht) simply has no basis
    // for a surface-stats value either, so both cases collapse to /nodata
    // in the final output; kSurfNoValue exists only so
    // ComputeSurfaceStatsGrid's single-noData contract isn't confused by
    // /nodata potentially being NaN (not reliably `==`-comparable to itself).
    if (enableSurfStats) {
        const std::vector<float>& sourceElev = (surfStatsSource == "mean") ? surfSourceMean : surfSourceMax;
        fusion::metrics::SurfaceStatsGrid surfGrid = fusion::metrics::ComputeSurfaceStatsGrid(
            sourceElev, cols, rows, cellSize, kSurfNoValue);
        surfStatsAreaRatio = std::move(surfGrid.surfaceAreaRatio);
        surfStatsRoughness = std::move(surfGrid.roughness);
        for (size_t i = 0; i < numCells; ++i) {
            if (surfStatsAreaRatio[i] == kSurfNoValue) surfStatsAreaRatio[i] = ND;
            if (surfStatsRoughness[i] == kSurfNoValue) surfStatsRoughness[i] = ND;
        }
    }

    // /strataraster: per-stratum bands, built the same way as in batch mode
    // (see BuildStrataRasterBands). Only built when /strataraster is set.
    if (enableStrataRaster) {
        strataRasterBands = BuildStrataRasterBands(grid, numStrataBuckets, numIntStrataBuckets, cellSize,
                                                   ND, sentinel.noheight.value);
    }

    // /rgbstrata: mean/stddev/min/max per selected spectral channel within
    // each height-stratum bucket -- [channel][bucket][statIdx][cell].
    if (enableRgbStrata) {
        size_t numStrataBuckets = strata.size() + 1;
        for (const auto& spec : spectralSelection.channels) {
            rgbStrataChannelPrefixes.push_back(spec.prefix);
            rgbStrataBands[spec.prefix] = std::vector<std::vector<float>>(
                numStrataBuckets * kStrataSimpleStatNames.size(), std::vector<float>(numCells, ND));
        }

        for (size_t i = 0; i < numCells; ++i) {
            const auto& cell = grid[i];
            if (cell.totalReturns == 0) continue;
            for (const auto& prefix : rgbStrataChannelPrefixes) {
                auto& bands = rgbStrataBands[prefix];
                const std::vector<std::vector<float>>* perPrefix = StrataSpectralValueBuckets(cell, prefix);
                for (size_t s = 0; s < numStrataBuckets; ++s) {
                    std::vector<double> bucketValsD;
                    if (perPrefix && s < perPrefix->size()) {
                        const auto& bucketVals = (*perPrefix)[s];
                        bucketValsD.assign(bucketVals.begin(), bucketVals.end());
                    }
                    fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucketValsD, bucketValsD.size());
                    size_t base = s * kStrataSimpleStatNames.size();
                    if (b.count > 0) {
                        bands[base + 0][i] = b.mean;
                        bands[base + 1][i] = b.stddev;
                        bands[base + 2][i] = b.min;
                        bands[base + 3][i] = b.max;
                    } else {
                        for (size_t k = 0; k < kStrataSimpleStatNames.size(); ++k) {
                            bands[base + k][i] = sentinel.noheight.value;
                        }
                    }
                }
            }
        }
    }

        auto tMetrics1 = std::chrono::steady_clock::now();
        secMetrics += std::chrono::duration<double>(tMetrics1 - tMetrics0).count();
    }

    auto tIO0 = std::chrono::steady_clock::now();

    double geotransform[6] = { gridMinX, cellSize, 0.0, gridMaxY, 0.0, -cellSize };
    std::string stem = isRasterInput
        ? inputPath.stem().string()
        : ((inputFiles.size() == 1) ? inputFiles[0].stem().string() : "merged_gridmetrics");
    if (auto outRoot = parser.GetOption("outroot")) {
        stem = *outRoot;
    }
    std::filesystem::path outRasterPath = outDir / (stem + "_gridmetrics.tif");

    struct BandDef {
        std::string name;
        const std::vector<float>& data;
    };

    std::vector<BandDef> bandDefs;
    {
        for (size_t k = 0; k < elevColNames.size(); ++k) {
            bandDefs.push_back({elevColNames[k], elevBands[k]});
        }
        bandDefs.push_back({"ht_profile_area", elevProfileArea});
        bandDefs.push_back({"canopy_cover", bandCover});
        bandDefs.push_back({"point_density", bandDensity});
        for (size_t rn = 0; rn < returnNumberBands.size(); ++rn) {
            bandDefs.push_back({"r" + std::to_string(rn + 1) + "count", returnNumberBands[rn]});
        }
        bandDefs.push_back({"allcover", bandAllCover});
        bandDefs.push_back({"afcover", bandAfCover});
        bandDefs.push_back({"allabovemean", bandAllAboveMean});
        bandDefs.push_back({"allabovemode", bandAllAboveMode});
        bandDefs.push_back({"afabovemean", bandAfAboveMean});
        bandDefs.push_back({"afabovemode", bandAfAboveMode});

        if (!noIntensity) {
            for (size_t k = 0; k < intColNames.size(); ++k) {
                bandDefs.push_back({intColNames[k], intBands[k]});
            }
        }

        for (const auto& prefix : spectralChannelPrefixes) {
            const auto& colNames = spectralColNames[prefix];
            const auto& bands = spectralBands[prefix];
            for (size_t k = 0; k < colNames.size(); ++k) {
                bandDefs.push_back({colNames[k], bands[k]});
            }
        }

        if (enableSurfStats) {
            bandDefs.push_back({"surface_area_ratio", surfStatsAreaRatio});
            bandDefs.push_back({"roughness", surfStatsRoughness});
        }

        for (size_t k = 0; k < strataRasterBands.names.size(); ++k) {
            bandDefs.push_back({strataRasterBands.names[k], strataRasterBands.data[k]});
        }

        if (enableRgbStrata) {
            size_t numStrataBuckets = strata.size() + 1;
            for (const auto& prefix : rgbStrataChannelPrefixes) {
                const auto& bands = rgbStrataBands[prefix];
                for (size_t s = 0; s < numStrataBuckets; ++s) {
                    std::ostringstream stratumLabel;
                    stratumLabel << std::setw(2) << std::setfill('0') << s;
                    std::string bandPrefix = prefix + "_stratum_" + stratumLabel.str() + "_";
                    size_t base = s * kStrataSimpleStatNames.size();
                    for (size_t k = 0; k < kStrataSimpleStatNames.size(); ++k) {
                        bandDefs.push_back({bandPrefix + kStrataSimpleStatNames[k], bands[base + k]});
                    }
                }
            }
        }

        if (enableExp) {
            for (const auto& name : expNames) {
                bandDefs.push_back({"exp_" + name, expBands[name]});
            }
        }
    }

    bool noRaster = parser.HasFlag("noraster");
    bool wantTable = parser.WasExplicit("output-table");

    std::string projWKT = !gridProjectionWKT.empty()
        ? gridProjectionWKT
        : (hasGround ? groundRaster.GetInfo().projectionWKT : "");

    bool isOutputOk = true;
    bool isCog = parser.HasFlag("cog");
    if (!noRaster) {
        if (outputMode == "singleband") {
            std::cout << "[GridMetrics] Writing Single-band GeoTIFF rasters to: " << outDir << "...\n";
            for (const auto& bdef : bandDefs) {
                std::filesystem::path bpath = outDir / (stem + "_" + bdef.name + ".tif");
                std::vector<BandDef> oneBand = {bdef};
                if (!WriteBandsToRaster(bpath, cols, rows, oneBand, projWKT, geotransform, rasterNoData.value, isCog)) {
                    isOutputOk = false;
                }
            }
        } else {
            std::cout << "[GridMetrics] Writing Multi-band GeoTIFF raster to: " << outRasterPath << " ("
                      << bandDefs.size() << " bands)...\n";
            if (!WriteBandsToRaster(outRasterPath, cols, rows, bandDefs, projWKT, geotransform, rasterNoData.value, isCog)) {
                isOutputOk = false;
            }
        }
    }

    // Export the full per-cell metrics table (CSV or SQLite) only when
    // /output-table was explicitly given -- no default-named file is ever
    // written on its own.
    if (wantTable) {
        constexpr double kNA = std::numeric_limits<double>::quiet_NaN();
        std::filesystem::path tablePath = *parser.GetOption("output-table");

        {
            std::vector<std::string> columnNames = {"Col", "Row", "X", "Y", "TotalReturns", "FirstReturns"};
        for (const auto& name : elevColNames) columnNames.push_back(name);
        columnNames.push_back("ht_profile_area");
        columnNames.push_back("CanopyCover");
        columnNames.push_back("PointDensity");
        for (int rn = 1; rn <= 9; ++rn) columnNames.push_back("r" + std::to_string(rn) + "count");
        for (const char* n : {"allcover", "afcover", "allabovemean", "allabovemode", "afabovemean", "afabovemode"}) {
            columnNames.push_back(n);
        }
        if (!noIntensity) {
            for (const auto& name : intColNames) columnNames.push_back(name);
        }
        for (const auto& prefix : spectralChannelPrefixes) {
            for (const auto& name : spectralColNames[prefix]) columnNames.push_back(name);
        }
        // strata.size() + 1 buckets, not strata.size() -- AssignStratumIndex
        // reserves one extra "above the last threshold" bucket, and the
        // per-row loop below already writes numStrataBuckets buckets' worth
        // of columns; a header short by one bucket here would silently
        // misalign every downstream column.
        for (size_t s = 0; !strata.empty() && s < strata.size() + 1; ++s) {
            std::ostringstream stratumLabel;
            stratumLabel << std::setw(2) << std::setfill('0') << s;
            std::string prefix = "stratum_" + stratumLabel.str() + "_";
            for (const auto& name : fusion::metrics::StrataStatBundleColumnNames(prefix)) columnNames.push_back(name);
        }
        for (size_t s = 0; !intStrata.empty() && !noIntensity && s < intStrata.size() + 1; ++s) {
            std::ostringstream stratumLabel;
            stratumLabel << std::setw(2) << std::setfill('0') << s;
            std::string prefix = "intstratum_" + stratumLabel.str() + "_";
            for (const auto& name : fusion::metrics::StrataStatBundleColumnNames(prefix)) columnNames.push_back(name);
        }
        if (enableRgbStrata) {
            for (const auto& prefix : rgbStrataChannelPrefixes) {
                for (size_t s = 0; s < strata.size() + 1; ++s) {
                    std::ostringstream stratumLabel;
                    stratumLabel << std::setw(2) << std::setfill('0') << s;
                    std::string bandPrefix = prefix + "_stratum_" + stratumLabel.str() + "_";
                    columnNames.push_back(bandPrefix + "mean");
                    columnNames.push_back(bandPrefix + "stddev");
                    columnNames.push_back(bandPrefix + "min");
                    columnNames.push_back(bandPrefix + "max");
                }
            }
        }
        if (enableExp) {
            for (const auto& name : expNames) columnNames.push_back(name);
        }

        fusion::table::RowTableWriter tableWriter;
        if (!tableWriter.Open(tablePath, columnNames)) {
            std::cerr << "Error: failed to open table output '" << tablePath.string() << "'.\n";
            isOutputOk = false;
        } else {
            std::cout << "[GridMetrics] Exporting per-cell metrics table to: " << tablePath.string() << "...\n";

            for (int r = 0; r < rows; ++r) {
                for (int c = 0; c < cols; ++c) {
                    size_t idx = r * cols + c;
                    const auto& cell = grid[idx];
                    double x = gridMinX + (c + 0.5) * cellSize;
                    double y = gridMaxY - (r + 0.5) * cellSize;
                    bool cellEmpty = (cell.totalReturns == 0); // /nodata applies to every column, including counts

                    std::vector<double> row;
                    row.push_back(c);
                    row.push_back(r);
                    row.push_back(x);
                    row.push_back(y);
                    row.push_back(cellEmpty ? kNA : static_cast<double>(cell.totalReturns));
                    row.push_back(cellEmpty ? kNA : static_cast<double>(cell.firstReturns));

                    for (const auto& band : elevBands) row.push_back(band[idx]);
                    row.push_back(elevProfileArea[idx]);
                    row.push_back(bandCover[idx]);
                    row.push_back(bandDensity[idx]);
                    for (const auto& band : returnNumberBands) row.push_back(band[idx]);
                    row.push_back(bandAllCover[idx]);
                    row.push_back(bandAfCover[idx]);
                    row.push_back(bandAllAboveMean[idx]);
                    row.push_back(bandAllAboveMode[idx]);
                    row.push_back(bandAfAboveMean[idx]);
                    row.push_back(bandAfAboveMode[idx]);
                    if (!noIntensity) {
                        for (const auto& band : intBands) row.push_back(band[idx]);
                    }
                    for (const auto& prefix : spectralChannelPrefixes) {
                        for (const auto& band : spectralBands[prefix]) row.push_back(band[idx]);
                    }

                    for (size_t s = 0; s < numStrataBuckets; ++s) {
                        if (cellEmpty) {
                            for (int k = 0; k < 6; ++k) row.push_back(kNA);
                            continue;
                        }
                        const std::vector<float>& bucketElev = StrataElevationBucket(cell, s);
                        std::vector<double> bucketElevD(bucketElev.begin(), bucketElev.end());
                        fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucketElevD, cell.totalReturns);
                        row.push_back(b.count);
                        row.push_back(b.proportion);
                        if (b.count > 0) {
                            row.push_back(b.mean);
                            row.push_back(b.stddev);
                            row.push_back(b.min);
                            row.push_back(b.max);
                        } else {
                            for (int k = 0; k < 4; ++k) row.push_back(sentinel.noheight.value);
                        }
                    }
                    for (size_t s = 0; s < numIntStrataBuckets; ++s) {
                        if (cellEmpty) {
                            for (int k = 0; k < 6; ++k) row.push_back(kNA);
                            continue;
                        }
                        const std::vector<float>& bucketInt = StrataIntensityBucket(cell, s);
                        std::vector<double> bucketIntD(bucketInt.begin(), bucketInt.end());
                        fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucketIntD, cell.totalReturns);
                        row.push_back(b.count);
                        row.push_back(b.proportion);
                        if (b.count > 0) {
                            row.push_back(b.mean);
                            row.push_back(b.stddev);
                            row.push_back(b.min);
                            row.push_back(b.max);
                        } else {
                            for (int k = 0; k < 4; ++k) row.push_back(sentinel.noheight.value);
                        }
                    }
                    if (enableRgbStrata) {
                        for (const auto& prefix : rgbStrataChannelPrefixes) {
                            const std::vector<std::vector<float>>* perPrefix = StrataSpectralValueBuckets(cell, prefix);
                            for (size_t s = 0; s < strata.size() + 1; ++s) {
                                if (cellEmpty) {
                                    for (int k = 0; k < 4; ++k) row.push_back(kNA);
                                    continue;
                                }
                                std::vector<double> bucketValsD;
                                if (perPrefix && s < perPrefix->size()) {
                                    const auto& bucketVals = (*perPrefix)[s];
                                    bucketValsD.assign(bucketVals.begin(), bucketVals.end());
                                }
                                fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucketValsD, bucketValsD.size());
                                if (b.count > 0) {
                                    row.push_back(b.mean);
                                    row.push_back(b.stddev);
                                    row.push_back(b.min);
                                    row.push_back(b.max);
                                } else {
                                    for (int k = 0; k < 4; ++k) row.push_back(sentinel.noheight.value);
                                }
                            }
                        }
                    }
                    if (enableExp) {
                        for (const auto& name : expNames) row.push_back(expBands[name][idx]);
                    }

                    tableWriter.WriteRow(row);
                }
            }
            tableWriter.Close();
        }
        }
    }
    // describe the height rounding beside the outputs
    std::vector<std::filesystem::path> outputPaths;
    if (!noRaster) {
        outputPaths.push_back(outputMode == "singleband" ? outDir / (stem + "_*.tif") : outRasterPath);
    }
    if (wantTable) {
        outputPaths.push_back(*parser.GetOption("output-table"));
    }
    std::filesystem::path metaPath = outDir / (stem + "_gridmetrics_meta.json");
    if (!fusion::metrics::WriteHeightRoundingMetadata(metaPath, heightRounding, "gridmetrics", commandLine, outputPaths)) {
        std::cerr << "Warning: could not write " << metaPath.string() << ".\n";
    }

    auto tIO1 = std::chrono::steady_clock::now();
    secIO = std::chrono::duration<double>(tIO1 - tIO0).count();

    if (enableProfile) {
        auto tProfileEnd = std::chrono::steady_clock::now();
        double secTotal = std::chrono::duration<double>(tProfileEnd - tProfileStart).count();
        double secOther = secTotal - (secReadDecomp + secBinning + secMetrics + secIO);
        if (secOther < 0.0) secOther = 0.0;

        std::cout << "\n"
                  << "================================================================================\n"
                  << "GridMetrics High-Resolution Execution Profile\n"
                  << "================================================================================\n"
                  << std::left << std::setw(36) << "Section"
                  << std::right << std::setw(12) << "Time (s)"
                  << std::setw(12) << "Percent\n"
                  << "--------------------------------------------------------------------------------\n";
        auto printRow = [&](const char* name, double sec) {
            double pct = (secTotal > 0.0) ? (sec / secTotal * 100.0) : 0.0;
            std::cout << std::left << std::setw(36) << name
                      << std::right << std::setw(10) << std::fixed << std::setprecision(3) << sec << " s"
                      << std::setw(10) << std::fixed << std::setprecision(1) << pct << " %\n";
        };
        printRow("Read & Decompression", secReadDecomp);
        printRow("Spatial Binning & Ground Lookup", secBinning);
        printRow("Metric Computation & Statistics", secMetrics);
        printRow("GeoTIFF Raster & Table I/O", secIO);
        printRow("Setup & Other", secOther);
        std::cout << "--------------------------------------------------------------------------------\n";
        printRow("Total Elapsed Time", secTotal);
        std::cout << "================================================================================\n\n";
    }

    if (!isOutputOk) {
        std::cerr << "Error: not every output could be written.\n";
        return fusion::lidar::InputFileLog::Instance().FinishRun(1);
    }
    std::cout << "[GridMetrics] Grid metrics processing completed successfully.\n";
    return fusion::lidar::InputFileLog::Instance().FinishRun(0);
}

