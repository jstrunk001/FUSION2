// gridmetrics.cpp : Comprehensive GridMetrics Executable for FUSION2
//
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/ParseUtil.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/raster/GDALRaster.h"
#include "fusion/raster/RasterPointReader.h"
#include "fusion/lidar/InputResolver.h"
#include "fusion/lidar/MergedPointCloudReader.h"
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
    // Raster input (a folder of rasters, or one raster/VRT run with /tilesize):
    // a folder is mosaicked into one VRT file in the output folder, and every
    // tile reads its own window of that raster.
    std::string rasterInputPath;
    fusion::raster::RasterInfo rasterInputInfo;
    if (isRasterInput) {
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

    std::string extentMessage;
    if (isRasterInput) {
        // pixels go straight to cells, so no buffer is read
        gridSpec.bufferDistance = 0.0;
        if (!fusion::batch::ResolveRasterProjectExtent(rasterInputInfo, hasExtent, gridSpec.resolution, gridSpec, extentMessage)) {
            std::cerr << "Error: " << extentMessage << "\n";
            return 1;
        }
    }else if (!fusion::batch::ResolveProjectExtent(inputDir, hasExtent, gridSpec.resolution, gridSpec, extentMessage)) {
        std::cerr << "Error: " << extentMessage << "\n";
        return 1;
    }
    if (!extentMessage.empty()) std::cout << "[GridMetrics] " << extentMessage << "\n";

    fusion::batch::PipelineJobOptions jobOpts;
    jobOpts.inputPointCloudDir = isRasterInput ? std::filesystem::path(rasterInputPath) : inputDir;
    jobOpts.outputDir = outDir;
    jobOpts.outputMode = parser.GetOption("output-mode").value_or("multiband");
    jobOpts.numThreads = std::stoi(parser.GetOption("threads").value_or("4"));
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

    // Resolve representative point format (for /rgb) and coordinate reference
    // system (WKT) from the input directory. Every tile uses these single
    // values so every tile's table schema and raster CRS match.
    if (isRasterInput) {
        jobOpts.projectionWKT = rasterInputInfo.projectionWKT;
    }else if (std::filesystem::exists(inputDir)) {
        for (const auto& entry : std::filesystem::directory_iterator(inputDir)) {
            if (!entry.is_regular_file()) continue;
            std::string ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
            if (ext != ".las" && ext != ".laz") continue;
            fusion::lidar::LASReader probeReader;
            if (probeReader.Open(entry.path())) {
                const auto& h = probeReader.GetHeader();
                if (!jobOpts.rgb.empty() && jobOpts.pointFormat == 0) {
                    jobOpts.pointFormat = h.pointFormat;
                }
                if (jobOpts.projectionWKT.empty() && !h.projectionWKT.empty()) {
                    jobOpts.projectionWKT = h.projectionWKT;
                }
                probeReader.Close();
                bool formatResolved = jobOpts.rgb.empty() || (jobOpts.pointFormat != 0);
                if (formatResolved && !jobOpts.projectionWKT.empty()) break;
            }
        }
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
    fusion::batch::StatusMessenger::Instance().SendStatus("Initializing gridmetrics batch/tiled pipeline...");

    fusion::batch::BatchPipeline pipeline(gridSpec, jobOpts);

    auto tileTask = [gridSpec, pointFilter, isRasterInput, rasterInputPath, nodataAsZero, heightRounding](const fusion::batch::TileInfo& tile, const fusion::batch::PipelineJobOptions& opts) -> bool {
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

        fusion::metrics::SpectralChannelSelection spectralSelection;
        if (!opts.rgb.empty()) {
            spectralSelection = fusion::metrics::ParseSpectralChannels(opts.rgb, opts.pointFormat);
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
                            extras.spectralValues[spec.prefix].push_back(static_cast<float>(pt.*(spec.field)));
                        }
                    }
                }
            }
        };

        // read the tile's pixels (raster input) or points (point cloud input)
        bool pointsRead = false;
        if (isRasterInput) {
            pointsRead = ForEachTilePixel(rasterInputPath, tile, nodataAsZero, onPoint);
        }else{
            pointsRead = fusion::batch::ForEachTilePoint(tile, opts.inputPointCloudDir, nullptr, onPoint);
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
            fusion::raster::GDALRaster raster;
            if (!raster.Create(outTif, cols, rows, static_cast<int>(bandDefs.size()), "Float32", "GTiff", opts.projectionWKT, geotransform, -9999.0)) {
                return false;
            }
            for (size_t b = 0; b < bandDefs.size(); ++b) {
                raster.SetBandDescription(static_cast<int>(b + 1), bandDefs[b].name);
                raster.WriteBandData(static_cast<int>(b + 1), bandDefs[b].data);
            }
            raster.Close();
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
            if (tableWriter.Open(tileTablePath, columnNames)) {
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

    bool ok = pipeline.ExecutePipeline(tileTask);

    // describe the height rounding beside the tile rasters
    std::filesystem::path metaPath = outDir / "gridmetrics_meta.json";
    if (!fusion::metrics::WriteHeightRoundingMetadata(metaPath, heightRounding, "gridmetrics", commandLine, {outDir})) {
        std::cerr << "Warning: could not write " << metaPath.string() << ".\n";
    }

    if (ok) {
        fusion::batch::StatusMessenger::Instance().SendStatus("gridmetrics batch/tiled processing completed successfully.");
    } else {
        fusion::batch::StatusMessenger::Instance().SendStatus("gridmetrics batch/tiled processing encountered errors.");
    }

    return ok ? 0 : 1;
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

    // Batch/tiled mode options (used only when the positional input is a directory --
    // see RunBatchTiledMode above). Ignored in single-file mode.
    parser.AddOption("extent", "Batch/tiled mode: project extent LLX,LLY,URX,URY (default: the extent of the input files, snapped to the cell size)");
    parser.AddOption("tilesize", "Batch/tiled mode: tile width,height in project units", "1000,1000");
    parser.AddOption("buffer", "Batch/tiled mode: tile buffer distance", "50");
    parser.AddOption("threads", "Number of worker threads. Batch/tiled mode: tiles processed at once. A single raster input: threads sharing the raster's pixels (and GDAL's decompression, unless GDAL_NUM_THREADS is set); the output does not depend on the thread count", "4");
    parser.AddFlag("vrt", "Batch/tiled mode: generate a GDAL Virtual Raster (.vrt) across tile rasters (on by default)");
    parser.AddFlag("merge", "Batch/tiled mode: merge the VRT into a single global GeoTIFF file");

    if (!parser.Parse(argc, argv)) {
        return 0;
    }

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
    // single raster or VRT given with /tilesize; a single raster without
    // /tilesize is processed whole, as before.
    bool nodataAsZero = parser.HasFlag("nodata-as-zero");
    bool isRasterFolder = DirectoryHoldsOnlyRasters(inputPath);
    bool isRasterFileTiled = std::filesystem::is_regular_file(inputPath) &&
                             IsRasterFileExtension(inputPath.extension().string()) &&
                             parser.WasExplicit("tilesize");
    if (isRasterFolder || isRasterFileTiled) {
        std::filesystem::create_directories(outDir);
        return RunBatchTiledMode(parser, inputPath, outDir, pointFilter, groundPathStr, true, nodataAsZero, commandLine);
    }
    if (std::filesystem::is_directory(inputPath)) {
        std::filesystem::create_directories(outDir);
        return RunBatchTiledMode(parser, inputPath, outDir, pointFilter, groundPathStr, false, false, commandLine);
    }

    double cellSize = std::stod(parser.GetOption("cellsize").value_or("10.0"));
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

        if (!lasReader.Open(inputFiles)) {
            std::cerr << "Error: Failed to open point cloud file(s).\n";
            return 1;
        }

        auto header = lasReader.GetHeader();
        std::cout << "[GridMetrics] Processing Point Cloud: " << (inputFiles.size() == 1 ? inputFiles[0].filename().string() : ("merged " + std::to_string(inputFiles.size()) + " files"))
                  << " (" << header.pointCount << " points)\n";
        gridMinX = header.minX;
        gridMinY = header.minY;
        gridMaxX = header.maxX;
        gridMaxY = header.maxY;
        gridProjectionWKT = header.projectionWKT;

        if (auto rgbOpt = parser.GetOption("rgb")) {
            spectralSelection = fusion::metrics::ParseSpectralChannels(*rgbOpt, header.pointFormat);
            for (const auto& token : spectralSelection.unknownTokens) {
                std::cerr << "Warning: /rgb channel '" << token << "' is not available for LAS point format "
                          << static_cast<int>(header.pointFormat) << " -- skipped.\n";
            }
        }
    }

    // Read only the part of the ground raster under the input (its extent
    // plus one cell size, and two ground cells, on every side) instead of
    // the whole file: a large ground model or a VRT of many ground tiles is
    // mostly outside one tile. A lookup outside that part reads its cell from
    // the file, so every value is the same as with the whole raster in
    // memory.
    if (hasGround) {
        bool isWindowSet = groundRaster.SetCacheWindowForExtent(
            gridMinX - cellSize, gridMinY - cellSize, gridMaxX + cellSize, gridMaxY + cellSize);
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

    // Height rounding for the ht_* metrics (see HeightRounding.h): units
    // from /zunits or the CRS (the input's, else the ground raster's), off
    // with /zexact
    std::string roundingWKT = !gridProjectionWKT.empty()
        ? gridProjectionWKT
        : (hasGround ? groundRaster.GetInfo().projectionWKT : "");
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

    int cols = static_cast<int>(std::ceil((gridMaxX - gridMinX) / cellSize));
    int rows = static_cast<int>(std::ceil((gridMaxY - gridMinY) / cellSize));
    if (cols <= 0) cols = 1;
    if (rows <= 0) rows = 1;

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
            int col = static_cast<int>((x - gridMinX) / cellSize);
            if (col == cols && x == gridMaxX) col = cols - 1;
            dsmColX[dsmCol] = x;
            if (col >= 0 && col < cols) cellColOfDsmCol[dsmCol] = col;
        }
        std::vector<double> dsmRowY(static_cast<size_t>(dsmInfo.height));
        std::vector<int> cellRowOfDsmRow(static_cast<size_t>(dsmInfo.height), -1);
        for (int dsmRow = 0; dsmRow < dsmInfo.height; ++dsmRow) {
            double y = fusion::raster::PixelCentreY(dsmInfo, dsmRow);
            int row = static_cast<int>((gridMaxY - y) / cellSize);
            if (row == rows && y == gridMinY) row = rows - 1;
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
            batch.reserve(kBatchSize);
            while (true) {
                auto tRead0 = std::chrono::steady_clock::now();
                batch.clear();
                fusion::lidar::PointRecord pt;
                while (batch.size() < kBatchSize && lasReader.ReadNextPoint(pt)) {
                    batch.push_back(pt);
                }
                auto tRead1 = std::chrono::steady_clock::now();
                secReadDecomp += std::chrono::duration<double>(tRead1 - tRead0).count();

                if (batch.empty()) break;

                auto tBin0 = std::chrono::steady_clock::now();
                for (const auto& p : batch) {
                    if (!pointFilter.Keep(p)) continue;
                    if (firstOnly && p.returnNumber != 1) continue;

                    int col = static_cast<int>((p.x - gridMinX) / cellSize);
                    int row = static_cast<int>((gridMaxY - p.y) / cellSize);
                    if (col == cols && p.x == gridMaxX) col = cols - 1;
                    if (row == rows && p.y == gridMinY) row = rows - 1;

                    if (col >= 0 && col < cols && row >= 0 && row < rows) {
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
                if (!pointFilter.Keep(pt)) {
                    continue;
                }

                if (firstOnly && pt.returnNumber != 1) {
                    continue;
                }

                int col = static_cast<int>((pt.x - gridMinX) / cellSize);
                int row = static_cast<int>((gridMaxY - pt.y) / cellSize);
                if (col == cols && pt.x == gridMaxX) col = cols - 1;
                if (row == rows && pt.y == gridMinY) row = rows - 1;

                if (col >= 0 && col < cols && row >= 0 && row < rows) {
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

    fusion::raster::GDALRaster outRaster;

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

    if (!noRaster) {
        if (outputMode == "singleband") {
            std::cout << "[GridMetrics] Writing Single-band GeoTIFF rasters to: " << outDir << "...\n";
            for (const auto& bdef : bandDefs) {
                std::filesystem::path bpath = outDir / (stem + "_" + bdef.name + ".tif");
                if (outRaster.Create(bpath, cols, rows, 1, "Float32", "GTiff", projWKT, geotransform, rasterNoData.value)) {
                    outRaster.SetBandDescription(1, bdef.name);
                    outRaster.WriteBandData(1, bdef.data);
                    outRaster.Close();
                }
            }
        } else {
            std::cout << "[GridMetrics] Writing Multi-band GeoTIFF raster to: " << outRasterPath << " ("
                      << bandDefs.size() << " bands)...\n";
            if (outRaster.Create(outRasterPath, cols, rows, static_cast<int>(bandDefs.size()), "Float32", "GTiff", projWKT, geotransform, rasterNoData.value)) {
                for (size_t b = 0; b < bandDefs.size(); ++b) {
                    outRaster.SetBandDescription(static_cast<int>(b + 1), bandDefs[b].name);
                    outRaster.WriteBandData(static_cast<int>(b + 1), bandDefs[b].data);
                }
                outRaster.Close();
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

    std::cout << "[GridMetrics] Grid metrics processing completed successfully.\n";
    return 0;
}

