// cloudmetrics.cpp : Modernized CloudMetrics Executable for FUSION2
//
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/InputCheckOptions.h"
#include "fusion/cli/ParseUtil.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/cli/CrsOptions.h"
#include "fusion/crs/LasCrs.h"
#include "fusion/raster/GDALRaster.h"
#include "fusion/raster/RasterPointReader.h"
#include <memory>
#include <limits>
#include <optional>
#include <cmath>
#include "fusion/batch/BatchPipeline.h"
#include "fusion/lidar/InputResolver.h"
#include "fusion/lidar/MergedPointCloudReader.h"
#include "fusion/lidar/PointFilter.h"
#include "fusion/metrics/ExperimentalMetrics.h"
#include "fusion/metrics/SurfaceStats.h"
#include "fusion/metrics/SentinelPolicy.h"
#include "fusion/metrics/PointCloudStats.h"
#include "fusion/metrics/SpectralChannels.h"
#include "fusion/geom/PolygonFeatureSet.h"

#include <iostream>
#include <fstream>
#include <vector>
#include <numeric>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <sstream>
#include <iomanip>

// CSV output writes the literal text "NA" wherever a value resolved to an
// NA sentinel, not the numeric NaN (Shared groundwork C) -- real computed
// statistics in this domain are never themselves NaN, so a NaN value
// uniquely identifies "this came from an NA-resolved /nodata or /noheight".
static void WriteCSVDouble(std::ofstream& out, double value) {
    if (std::isnan(value)) {
        out << "NA";
    } else {
        out << value;
    }
}

struct CloudStatsRow {
    uint64_t totalPoints{0};
    uint64_t pointsAboveMinHt{0};
    double canopyCover{0.0};
    std::vector<float> elevVals; // PointStatBundleAsVector("ht_") order, or all-sentinel
    float elevProfileArea{0.0f};
    std::vector<float> intVals;  // same, for intensities
};

// Reduces one point set's already-height-filtered elevations (heights) and
// intensities plus its unfiltered totalPts/ptsAboveMin counts into one CSV
// row's worth of values. Shared by the single-cloud path (called once) and
// /shape polygon mode (called once per feature) so the two modes can't
// drift apart numerically. Applies Shared groundwork C's two-tier sentinel
// rule: totalPts == 0 (nothing at all landed here) resolves every field,
// including the counts themselves, to /nodata; totalPts > 0 but
// heights.empty() (points exist but none clear /minht) resolves only the
// height-filtered fields (ht_*, int_*, ht_profile_area) to /noheight --
// canopyCover is well-defined directly from the unfiltered return count, so
// it's never subject to /noheight.
static CloudStatsRow ComputeCloudStats(
        std::vector<double> heights, std::vector<double> intensities,
        uint64_t totalPts, uint64_t ptsAboveMin,
        size_t elevColCount, size_t intColCount,
        const fusion::metrics::SentinelPolicy& policy) {
    CloudStatsRow row;
    row.totalPoints = totalPts;
    row.pointsAboveMinHt = ptsAboveMin;

    double ND = policy.nodata.value;
    double NH = policy.noheight.value;
    row.canopyCover = ND;
    row.elevVals.assign(elevColCount, static_cast<float>(ND));
    row.elevProfileArea = static_cast<float>(ND);
    row.intVals.assign(intColCount, static_cast<float>(ND));

    if (totalPts == 0) {
        return row;
    }

    row.canopyCover = (static_cast<double>(ptsAboveMin) / totalPts) * 100.0;

    if (!heights.empty()) {
        std::vector<float> heightsF(heights.begin(), heights.end());
        fusion::metrics::PointStatBundle bundle = fusion::metrics::ComputePointStatBundle(heightsF);
        row.elevVals = fusion::metrics::PointStatBundleAsVector(bundle);
        row.elevProfileArea = fusion::metrics::ComputeProfileArea(bundle);
    } else {
        row.elevVals.assign(elevColCount, static_cast<float>(NH));
        row.elevProfileArea = static_cast<float>(NH);
    }

    if (!intensities.empty()) {
        std::vector<float> intensitiesF(intensities.begin(), intensities.end());
        fusion::metrics::PointStatBundle bundle = fusion::metrics::ComputePointStatBundle(intensitiesF);
        row.intVals = fusion::metrics::PointStatBundleAsVector(bundle);
    } else {
        row.intVals.assign(intColCount, static_cast<float>(NH));
    }

    return row;
}

// Writes one CSV row's stat fields, starting from TotalPoints -- callers
// write their own leading identity column(s) (Filename, or
// FeatureIndex/Label) and the comma separating them from this row first.
static void WriteCloudStatsRow(std::ofstream& outFile, const CloudStatsRow& row) {
    if (row.totalPoints == 0) {
        outFile << "NA,NA,";
    } else {
        outFile << row.totalPoints << "," << row.pointsAboveMinHt << ",";
    }
    WriteCSVDouble(outFile, row.canopyCover);
    for (float v : row.elevVals) {
        outFile << ",";
        WriteCSVDouble(outFile, v);
    }
    outFile << ",";
    WriteCSVDouble(outFile, row.elevProfileArea);
    for (float v : row.intVals) {
        outFile << ",";
        WriteCSVDouble(outFile, v);
    }
}

// /strata and /intstrata (item 6): both bucket points by elevation using
// the shared fusion::metrics::AssignStratumIndex helper, identical bucket
// boundary semantics to gridmetrics -- but /strata's buckets hold each
// point's elevation (an elevation statistic bundle per bucket) while
// /intstrata's buckets hold each point's intensity (an intensity statistic
// bundle per bucket), so the two options can use independent threshold
// lists and independent bucket counts.
static void AssignToStrataBuckets(
        double elevation, double intensity,
        const std::vector<double>& strata, std::vector<std::vector<double>>& strataElevBuckets,
        const std::vector<double>& intStrata, std::vector<std::vector<double>>& intStrataIntBuckets) {
    if (!strata.empty()) {
        strataElevBuckets[fusion::metrics::AssignStratumIndex(elevation, strata)].push_back(elevation);
    }
    if (!intStrata.empty()) {
        intStrataIntBuckets[fusion::metrics::AssignStratumIndex(elevation, intStrata)].push_back(intensity);
    }
}

static void WriteStrataHeader(std::ofstream& out, size_t numBuckets, const std::string& prefixBase) {
    for (size_t s = 0; s < numBuckets; ++s) {
        std::ostringstream label;
        label << std::setw(2) << std::setfill('0') << s;
        std::string prefix = prefixBase + label.str() + "_";
        for (const auto& name : fusion::metrics::StrataStatBundleColumnNames(prefix)) {
            out << "," << name;
        }
    }
}

// cellEmpty (totalPts == 0 for the whole cloud/feature) forces every column
// to /nodata, matching every other column in the row; otherwise each
// bucket's count/proportion are always real (a return count is always
// well-defined once the cloud/feature has data), and mean/stddev/min/max
// fall back to /noheight only for a bucket that itself has zero points.
// Six simplified metrics per bucket (count, proportion, mean, stddev, min,
// max) in place of the full ~40-field statistic bundle.
static void WriteStrataColumns(std::ofstream& out, const std::vector<std::vector<double>>& buckets,
                                uint64_t totalPts, const fusion::metrics::SentinelPolicy& policy, bool cellEmpty) {
    for (const auto& bucket : buckets) {
        if (cellEmpty) {
            out << ",NA,NA,NA,NA,NA,NA";
            continue;
        }
        fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucket, totalPts);
        out << "," << b.count << ",";
        WriteCSVDouble(out, b.proportion);
        if (b.count > 0) {
            out << ","; WriteCSVDouble(out, b.mean);
            out << ","; WriteCSVDouble(out, b.stddev);
            out << ","; WriteCSVDouble(out, b.min);
            out << ","; WriteCSVDouble(out, b.max);
        } else {
            for (int k = 0; k < 4; ++k) { out << ","; WriteCSVDouble(out, policy.noheight.value); }
        }
    }
}

// /rgbstrata (new): each stratum bucket's spectral-channel values, indexed
// [channel][bucket] -- populated unconditionally alongside /strata's own
// elevation buckets (not gated by /minht), since height-strata partitioning
// covers the whole vertical return profile, not just canopy returns.
static void AssignToSpectralStrataBuckets(
        double elevation, const fusion::lidar::PointRecord& pt, const std::vector<double>& strata,
        const std::vector<fusion::metrics::SpectralChannelSpec>& channels,
        std::vector<std::vector<std::vector<double>>>& spectralStrataBuckets) {
    if (strata.empty() || channels.empty()) return;
    size_t sIdx = fusion::metrics::AssignStratumIndex(elevation, strata);
    for (size_t c = 0; c < channels.size(); ++c) {
        spectralStrataBuckets[c][sIdx].push_back(static_cast<double>(pt.*(channels[c].field)));
    }
}

static void WriteSpectralStrataHeader(std::ofstream& out, size_t numBuckets,
                                       const std::vector<fusion::metrics::SpectralChannelSpec>& channels) {
    for (const auto& spec : channels) {
        for (size_t s = 0; s < numBuckets; ++s) {
            std::ostringstream label;
            label << std::setw(2) << std::setfill('0') << s;
            std::string prefix = spec.prefix + "_stratum_" + label.str() + "_";
            out << "," << prefix << "mean," << prefix << "stddev," << prefix << "min," << prefix << "max";
        }
    }
}

// Four metrics per channel per bucket (mean, stddev, min, max) -- count and
// proportion are already reported once by the elevation /strata columns
// sharing the same bucket boundaries, so they aren't repeated here.
static void WriteSpectralStrataColumns(std::ofstream& out,
                                        const std::vector<std::vector<std::vector<double>>>& spectralStrataBuckets,
                                        const fusion::metrics::SentinelPolicy& policy, bool cellEmpty) {
    for (const auto& perChannelBuckets : spectralStrataBuckets) {
        for (const auto& bucket : perChannelBuckets) {
            if (cellEmpty) {
                out << ",NA,NA,NA,NA";
                continue;
            }
            fusion::metrics::StrataStatBundle b = fusion::metrics::ComputeStrataStatBundle(bucket, bucket.size());
            if (b.count > 0) {
                out << ","; WriteCSVDouble(out, b.mean);
                out << ","; WriteCSVDouble(out, b.stddev);
                out << ","; WriteCSVDouble(out, b.min);
                out << ","; WriteCSVDouble(out, b.max);
            } else {
                for (int k = 0; k < 4; ++k) { out << ","; WriteCSVDouble(out, policy.noheight.value); }
            }
        }
    }
}

// /rgb: (item 7) -- one full statistic bundle per selected spectral
// channel, same call shape as ht_/int_ but looped over the channel list.
// Applies the same /noheight-when-empty-but-not-nodata rule as int_.
static void WriteSpectralHeader(std::ofstream& out, const std::vector<fusion::metrics::SpectralChannelSpec>& channels) {
    for (const auto& spec : channels) {
        for (const auto& name : fusion::metrics::PointStatBundleColumnNames(spec.prefix + "_")) {
            out << "," << name;
        }
    }
}

static void WriteSpectralColumns(std::ofstream& out, const std::vector<fusion::metrics::SpectralChannelSpec>& channels,
                                  const std::vector<std::vector<double>>& valuesByChannel,
                                  size_t bundleColCount, const fusion::metrics::SentinelPolicy& policy, bool cellEmpty) {
    for (size_t c = 0; c < channels.size(); ++c) {
        if (cellEmpty) {
            for (size_t k = 0; k < bundleColCount; ++k) out << ",NA";
            continue;
        }
        const auto& vals = valuesByChannel[c];
        if (!vals.empty()) {
            std::vector<float> valsF(vals.begin(), vals.end());
            fusion::metrics::PointStatBundle bundle = fusion::metrics::ComputePointStatBundle(valsF);
            for (float v : fusion::metrics::PointStatBundleAsVector(bundle)) {
                out << ",";
                WriteCSVDouble(out, v);
            }
        } else {
            for (size_t k = 0; k < bundleColCount; ++k) {
                out << ",";
                WriteCSVDouble(out, policy.noheight.value);
            }
        }
    }
}

int main(int argc, char* argv[]) {
    fusion::cli::ArgumentParser parser("cloudmetrics", "Computes Summary Metrics for Point Cloud Clips");
    parser.SetPositionalArgsUsage("<input.las/laz or directory> [optional ground DTM path]");
    parser.AddOption("output", "Output CSV file path", "cloud_metrics.csv");
    parser.AddOption("ground", "Path to ground DEM raster for height normalization, or a directory of DTM tiles to mosaic on the fly");
    parser.AddOption("minht", "Minimum height cutoff for canopy metrics (in output vertical units, after /zmult and /zshift)", "2.0");
    parser.AddOption("cellsize", "Grid cell size for 2D area/volume metrics (same units as the input)", "10.0");
    parser.AddOption("voxelsize", "3D voxel resolution for voxel volume metrics (same units as the input)", "20.0");
    parser.AddFlag("exp", "Compute additional experimental metrics from RSForTools");
    parser.AddFlag("surfstats", "Compute surface area ratio, roughness, planimetric area, and 3D surface area from a /cellsize elevation grid (top-of-cloud max per cell). Not available with /shape.");
    parser.AddFlag("nodata-as-zero", "Raster input only: count missing-data pixels (NaN or the raster's NoData value) as zero-height returns instead of skipping them -- for canopy height models where missing pixels are bare ground");
    parser.AddOption("shape", "Polygon shapefile -- compute one metrics row per polygon feature instead of one row for the whole cloud");
    parser.AddOption("field", "Attribute field used to label each /shape polygon's output row; falls back to a zero-padded feature index when omitted or missing on a feature");
    parser.AddOption("nodata", "Value for a cloud/feature with zero points at all: NA, or a number such as 0, -9999, or inf", "NA");
    parser.AddOption("noheight", "Value for height-dependent columns when points exist but none clear the height cutoff: NA, or a number such as 0, -9999, or inf", "0");
    parser.AddOption("strata", "Comma-separated height strata thresholds (e.g. 0.5,2.0,5.0,10.0,20.0) -- same syntax as gridmetrics' /strata. Appends stratum_N_count/proportion plus a full elevation statistic bundle per bucket.");
    parser.AddOption("intstrata", "Comma-separated height thresholds bucketing points the same way as /strata, but reporting an intensity statistic bundle per bucket instead of elevation (defaults to /strata's thresholds if omitted).");
    parser.AddOption("rgb", "Comma-separated spectral channels to compute a statistic bundle for: R, G, B, N, or all (every channel the input file's LAS point format actually carries)");
    parser.AddFlag("rgbstrata", "With /rgb and /strata both set, also report a mean/stddev/min/max bundle per selected spectral channel within each height-stratum bucket (<channel>_stratum_NN_*).");
    fusion::lidar::PointFilter::RegisterOptions(parser);
    fusion::cli::ZTransform::RegisterOptions(parser);
    fusion::cli::ZTransform::RegisterGroundOptions(parser);
    fusion::cli::CrsOptions::RegisterOptions(parser);
    fusion::cli::InputCheckOptions::RegisterOptions(parser);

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

    std::string outputPath = parser.GetOption("output").value_or("cloud_metrics.csv");
    double minHt = std::stod(parser.GetOption("minht").value_or("2.0"));
    double cellSize = std::stod(parser.GetOption("cellsize").value_or("10.0"));
    double voxelSize = std::stod(parser.GetOption("voxelsize").value_or("20.0"));
    bool enableExp = parser.HasFlag("exp");
    bool enableSurfStats = parser.HasFlag("surfstats");
    std::string fieldName = parser.GetOption("field").value_or("");

    fusion::metrics::SentinelPolicy sentinel;
    sentinel.nodata = fusion::metrics::ParseSentinelOption(parser.GetOption("nodata").value_or("NA"));
    sentinel.noheight = fusion::metrics::ParseSentinelOption(parser.GetOption("noheight").value_or("0"));

    std::vector<double> strata = parser.GetOption("strata") ? fusion::cli::ParseFloatList(*parser.GetOption("strata")) : std::vector<double>{};
    std::vector<double> intStrata = parser.GetOption("intstrata") ? fusion::cli::ParseFloatList(*parser.GetOption("intstrata")) : strata;
    size_t numStrataBuckets = strata.empty() ? 0 : strata.size() + 1;

    std::vector<std::string> elevColNames = fusion::metrics::PointStatBundleColumnNames("ht_");
    std::vector<std::string> intColNames = fusion::metrics::PointStatBundleColumnNames("int_");
    // Column count for /rgb's own whole-cloud/feature per-channel bundle
    // (unaffected by the /strata simplification below -- still the full
    // ~38-stat bundle, same as ht_/int_).
    size_t fullBundleColCount = fusion::metrics::PointStatBundleColumnNames("").size();

    fusion::lidar::PointFilter pointFilter = fusion::lidar::PointFilter::FromParser(parser);
    fusion::cli::ZTransform zTransform = fusion::cli::ZTransform::FromParser(parser);
    fusion::cli::ZTransform groundTransform = fusion::cli::ZTransform::FromGroundParser(parser);

    // coordinate system options (/outcrs, /incrs, /dtmcrs, /noautoz)
    fusion::cli::CrsOptions crsOptions;
    {
        std::string crsError;
        if (!fusion::cli::CrsOptions::FromParser(parser, crsOptions, crsError)) {
            std::cerr << "Error: " << crsError << "\n";
            return 1;
        }
    }

    // 1. Resolve ground surface DTM (single file or directory of tiles)
    fusion::raster::GDALRaster groundRaster;
    bool hasGround = false;
    std::string groundPathStr;
    if (auto groundPath = parser.GetOption("ground")) {
        groundPathStr = *groundPath;
    } else if (posArgs.size() > 1 && (std::filesystem::is_directory(posArgs.back()) ||
                                      posArgs.back().find(".tif") != std::string::npos ||
                                      posArgs.back().find(".dtm") != std::string::npos ||
                                      posArgs.back().find(".img") != std::string::npos ||
                                      posArgs.back().find(".asc") != std::string::npos)) {
        groundPathStr = posArgs.back();
    }
    // The height columns are named ht_* in every run; without a ground model
    // they hold the input Z values as read, so say so once.
    if (groundPathStr.empty()) {
        std::cout << "Note: no /ground given, so the ht_* columns hold the input Z values as read: "
                  << "elevations above the vertical datum for a point cloud, heights for a canopy height raster.\n";
    }
    if (!groundPathStr.empty()) {
        hasGround = groundRaster.Open(groundPathStr);
        if (hasGround) {
            const auto& gi = groundRaster.GetInfo();
            std::cout << "[CloudMetrics] Loaded ground surface DEM: " << groundPathStr
                      << " | Extent: [" << gi.minX << ", " << gi.minY << "] to [" << gi.maxX << ", " << gi.maxY << "]"
                      << " | Size: " << gi.width << "x" << gi.height << " | NoData: " << gi.noDataValue << "\n";
        } else {
            std::cerr << "Warning: Failed to open ground DEM: " << groundPathStr << ". Processing using raw elevations.\n";
        }
    }

    // 2. Resolve polygon feature set, if /shape was given
    fusion::geom::PolygonFeatureSet featureSet;
    bool haveShape = false;
    if (auto shapePath = parser.GetOption("shape")) {
        if (!featureSet.LoadShapefile(*shapePath, fieldName)) {
            std::cerr << "Error: Failed to load polygon shapefile: " << *shapePath << "\n";
            return 1;
        }
        haveShape = true;
    }

    // 3. Resolve the input: a raster (a file, a VRT, or a folder holding only
    //    rasters) is read pixel by pixel as first returns at the pixel
    //    centers; anything else is a LAS/LAZ point cloud
    bool isRasterInput = fusion::batch::DirectoryHoldsOnlyRasters(posArgs[0]) ||
                         (std::filesystem::is_regular_file(posArgs[0]) &&
                          fusion::batch::IsRasterFileExtension(std::filesystem::path(posArgs[0]).extension().string()));
    bool nodataAsZero = parser.HasFlag("nodata-as-zero");
    if (nodataAsZero && !isRasterInput) {
        std::cerr << "Warning: /nodata-as-zero applies to raster input only -- ignored.\n";
    }

    std::vector<std::filesystem::path> inputFiles;
    fusion::lidar::MergedPointCloudReader reader;
    fusion::raster::RasterPointReader rasterReader;
    fusion::lidar::LASHeaderInfo inputHeader;

    // the CRS the points (or pixels) are read in, for comparing with the ground raster
    fusion::crs::CoordRef pointsCrs;

    // rasters read one by one with their pixels converted (see below)
    std::vector<std::unique_ptr<fusion::raster::RasterPointReader>> convertedRasterReaders;
    size_t nextConvertedRaster = 0;

    if (isRasterInput) {

        // A. the rasters and the CRS each declares
        std::vector<std::filesystem::path> rasterFiles;
        if (std::filesystem::is_directory(posArgs[0])) {
            rasterFiles = fusion::raster::GDALRaster::ListRasterFiles(posArgs[0]);
        }else{
            rasterFiles.push_back(posArgs[0]);
        }
        if (rasterFiles.empty()) {
            std::cerr << "Error: no raster files found in " << posArgs[0] << ".\n";
            return 1;
        }
        std::vector<fusion::raster::RasterInfo> rasterInfos;
        std::vector<fusion::crs::CoordRef> rasterCrs;
        for (size_t raster_i = 0; raster_i < rasterFiles.size(); ++raster_i) {
            fusion::raster::GDALRaster rasterProbe;
            if (!rasterProbe.Open(rasterFiles[raster_i])) {
                std::cerr << "Error: Failed to open input raster: " << rasterFiles[raster_i].string() << "\n";
                return 1;
            }
            rasterInfos.push_back(rasterProbe.GetInfo());
            fusion::crs::CoordRef crs_i;
            std::string rasterCrsProblem;
            if (!rasterProbe.GetInfo().projectionWKT.empty()) {
                crs_i = fusion::crs::CoordRef::FromText(rasterProbe.GetInfo().projectionWKT, rasterCrsProblem);
            }
            rasterCrs.push_back(crs_i);
            rasterProbe.Close();
        }

        // B. choose the CRS the pixels are read in; /incrs replaces what each raster declares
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
        pointsCrs = rasterSurvey.targetCrs;
        bool isRasterConverted = crsOptions.HasOutCrs() || rasterSurvey.isConversionNeeded;

        if (!isRasterConverted) {

            // C. one CRS: a folder of rasters is mosaicked into a VRT file next to the output table
            std::filesystem::path rasterPath = posArgs[0];
            if (std::filesystem::is_directory(rasterPath)) {
                std::filesystem::path outputFolder = std::filesystem::path(outputPath).parent_path();
                if (outputFolder.empty()) outputFolder = ".";
                rasterPath = outputFolder / "input_raster_mosaic.vrt";
                if (!fusion::raster::GDALRaster::BuildVRTFromDirectory(posArgs[0], rasterPath)) {
                    std::cerr << "Error: could not mosaic the raster files in " << posArgs[0] << ".\n";
                    return 1;
                }
            }
            if (!rasterReader.Open(rasterPath, nodataAsZero)) {
                std::cerr << "Error: Failed to open input raster: " << rasterPath.string() << "\n";
                return 1;
            }
            inputFiles.push_back(rasterPath);
            const auto& rasterInfo = rasterReader.GetInfo();
            inputHeader.minX = rasterInfo.minX;
            inputHeader.maxX = rasterInfo.maxX;
            inputHeader.minY = rasterInfo.minY;
            inputHeader.maxY = rasterInfo.maxY;
            std::cout << "[CloudMetrics] Raster input: each pixel counts as one first return at its center ("
                      << rasterInfo.width << "x" << rasterInfo.height << " pixels).\n";
        }else{

            // D. several CRSs, or /outcrs: read each raster on its own and convert its pixel centers
            double unionMinX = std::numeric_limits<double>::max();
            double unionMinY = std::numeric_limits<double>::max();
            double unionMaxX = std::numeric_limits<double>::lowest();
            double unionMaxY = std::numeric_limits<double>::lowest();
            for (size_t raster_i = 0; raster_i < rasterFiles.size(); ++raster_i) {
                auto rasterReader_i = std::make_unique<fusion::raster::RasterPointReader>();
                if (!rasterReader_i->Open(rasterFiles[raster_i], nodataAsZero)) {
                    std::cerr << "Error: Failed to open input raster: " << rasterFiles[raster_i].string() << "\n";
                    return 1;
                }
                const fusion::raster::RasterInfo& info_i = rasterInfos[raster_i];
                double extentMinX = info_i.minX;
                double extentMinY = info_i.minY;
                double extentMaxX = info_i.maxX;
                double extentMaxY = info_i.maxY;
                const fusion::crs::CoordRef& crs_i = rasterCrs[raster_i];
                bool is_horizontal_different = !crs_i.IsEmpty() && !crs_i.IsConsistentHoriz(pointsCrs);
                bool is_unit_different = !crs_i.IsEmpty() && crsOptions.convertHeights && !crs_i.IsConsistentZUnits(pointsCrs);
                if (is_horizontal_different || is_unit_different) {
                    const fusion::crs::CoordTransform& toTarget = fusion::crs::CoordTransform::Get(crs_i, pointsCrs);
                    rasterReader_i->SetConversion(&toTarget);
                    bool is_extent_converted = toTarget.TransformExtent(
                        info_i.minX, info_i.minY, info_i.maxX, info_i.maxY, extentMinX, extentMinY, extentMaxX, extentMaxY);
                    if (!is_extent_converted) {
                        std::cerr << "Error: the extent of raster '" << rasterFiles[raster_i].string()
                                  << "' could not be converted to " << pointsCrs.Name() << ".\n";
                        return 1;
                    }
                }
                unionMinX = (std::min)(unionMinX, extentMinX);
                unionMinY = (std::min)(unionMinY, extentMinY);
                unionMaxX = (std::max)(unionMaxX, extentMaxX);
                unionMaxY = (std::max)(unionMaxY, extentMaxY);
                inputFiles.push_back(rasterFiles[raster_i]);
                convertedRasterReaders.push_back(std::move(rasterReader_i));
            }
            inputHeader.minX = unionMinX;
            inputHeader.maxX = unionMaxX;
            inputHeader.minY = unionMinY;
            inputHeader.maxY = unionMaxY;
            if (!rasterSurvey.summary.empty()) {
                std::cerr << "Warning: " << rasterSurvey.summary << "\n";
            }
            std::cout << "[CloudMetrics] Raster input: " << rasterFiles.size() << " raster file(s), each pixel counts as one first return at its center,"
                      << " converted to " << pointsCrs.Name() << " (" << pointsCrs.Codes() << ") when in another system.\n";
        }
    }else{
        inputFiles = fusion::lidar::ResolveInputFiles(posArgs);
        if (inputFiles.empty()) {
            std::cerr << "Error: No valid .las, .laz, or raster files found from input arguments.\n";
            return 1;
        }

        // A. the CRS of every file, and the CRS they are all read in
        std::vector<fusion::crs::CoordRef> pointFileCrs = fusion::cli::CrsOptions::ReadPointFileCrs(inputFiles);
        fusion::cli::CrsOptions::InputCrsSurvey pointSurvey = crsOptions.SurveyInputCrs(pointFileCrs);
        if (!pointSurvey.error.empty()) {
            std::cerr << "Error: " << pointSurvey.error << "\n";
            return 1;
        }
        pointsCrs = pointSurvey.targetCrs;
        fusion::lidar::Reprojection reprojection;
        if (crsOptions.HasOutCrs() || pointSurvey.isConversionNeeded) {
            reprojection = crsOptions.ToReprojection(pointSurvey.targetCrs);
        }
        if (!pointSurvey.summary.empty()) {
            std::cerr << "Warning: " << pointSurvey.summary << "\n";
        }

        // B. open the files, converting each as it is read when needed
        std::string reprojectionMessage;
        if (!reader.Open(inputFiles, reprojection, reprojectionMessage)) {
            std::cerr << "Error: Failed to open input point cloud(s)"
                      << (reprojectionMessage.empty() ? std::string() : ": " + reprojectionMessage) << ".\n";
            return 1;
        }
        if (!reprojectionMessage.empty()) {
            std::cerr << "Warning: " << reprojectionMessage << "\n";
        }
        if (reprojection.IsActive()) {
            std::cout << "[CloudMetrics] Points are read in " << pointsCrs.Name() << " (" << pointsCrs.Codes() << ").\n";
            if (haveShape) {
                std::cerr << "Note: /shape polygons are used as given, so they must be in " << pointsCrs.Name()
                          << " (" << pointsCrs.Codes() << "), the system the points are read in.\n";
            }
        }
        inputHeader = reader.GetHeader();
    }

    // one way to read the next point and to close the input, for any kind of input
    auto readNextPoint = [&](fusion::lidar::PointRecord& nextPoint) -> bool {
        if (!isRasterInput) {
            return reader.ReadNextPoint(nextPoint);
        }
        if (convertedRasterReaders.empty()) {
            return rasterReader.ReadNextPoint(nextPoint);
        }
        while (nextConvertedRaster < convertedRasterReaders.size()) {
            if (convertedRasterReaders[nextConvertedRaster]->ReadNextPoint(nextPoint)) {
                return true;
            }
            nextConvertedRaster++;
        }
        return false;
    };
    auto closeInput = [&]() {
        if (isRasterInput) {
            rasterReader.Close();
            for (size_t reader_i = 0; reader_i < convertedRasterReaders.size(); ++reader_i) {
                convertedRasterReaders[reader_i]->Close();
            }
        }else{
            reader.Close();
        }
    };
    // A ground raster in another CRS or height unit than the points is read at
    // each point converted to the raster's CRS
    fusion::cli::CrsOptions::GroundConversion groundConversion;
    if (hasGround) {
        groundConversion = crsOptions.PrepareGroundConversion(pointsCrs, groundRaster.GetInfo().projectionWKT);
        if (!groundConversion.error.empty()) {
            std::cerr << "Error: " << groundConversion.error << "\n";
            return 1;
        }
        if (!groundConversion.warning.empty()) {
            std::cerr << "Warning: " << groundConversion.warning << "\n";
        }
    }
    auto sampleGround = [&](double x, double y) -> std::optional<double> {
        if (!groundConversion.IsActive()) {
            return groundRaster.GetElevation(x, y);
        }
        double groundX = x;
        double groundY = y;
        size_t n_failed = groundConversion.pointsToGround->Transform(&groundX, &groundY, nullptr, 1, sizeof(double));
        if (n_failed > 0 || !std::isfinite(groundX) || !std::isfinite(groundY)) {
            return std::nullopt;
        }
        std::optional<double> groundValue = groundRaster.GetElevation(groundX, groundY);
        if (!groundValue.has_value()) {
            return std::nullopt;
        }
        return *groundValue * groundConversion.valueFactor;
    };

    // point filters (return number, class, scan angle) do not describe pixels
    auto isPointKept = [&](const fusion::lidar::PointRecord& testPoint) -> bool {
        return isRasterInput || pointFilter.Keep(testPoint);
    };

    // /rgb: -- a requested channel absent from the file's point format is a
    // printed warning, never a hard failure, since a batch run over
    // mixed-format tiles is a real, expected case.
    fusion::metrics::SpectralChannelSelection spectralSelection;
    if (auto rgbOpt = parser.GetOption("rgb")) {
        spectralSelection = fusion::metrics::ParseSpectralChannels(*rgbOpt, inputHeader.pointFormat);
        for (const auto& token : spectralSelection.unknownTokens) {
            std::cerr << "Warning: /rgb channel '" << token << "' is not available for "
                      << (isRasterInput ? std::string("raster input") : "LAS point format " + std::to_string(static_cast<int>(inputHeader.pointFormat)))
                      << " -- skipped.\n";
        }
    }

    bool enableRgbStrata = parser.HasFlag("rgbstrata");
    if (enableRgbStrata && (strata.empty() || spectralSelection.channels.empty())) {
        std::cerr << "Warning: /rgbstrata requires both /strata and /rgb to be set -- ignored.\n";
        enableRgbStrata = false;
    }

    std::ofstream outFile(outputPath);
    if (!outFile.is_open()) {
        std::cerr << "Error: Failed to create output CSV file: " << outputPath << "\n";
        return 1;
    }

    auto expNames = enableExp ? fusion::metrics::GetExperimentalMetricsNames() : std::vector<std::string>{};

    if (haveShape) {
        std::cout << "[CloudMetrics] Processing point cloud metrics for " << inputFiles.size()
                  << " file(s) against " << featureSet.FeatureCount() << " polygon feature(s)...\n";

        // A point belongs to at most one feature, so this is one
        // accumulator's worth of memory per point, not N -- the full,
        // uncropped cloud is streamed exactly once.
        std::vector<std::vector<double>> heightsByFeature(featureSet.FeatureCount());
        std::vector<std::vector<double>> intensitiesByFeature(featureSet.FeatureCount());
        std::vector<std::vector<fusion::metrics::Point3D>> pointsByFeature(
            enableExp ? featureSet.FeatureCount() : 0);
        std::vector<uint64_t> totalPtsByFeature(featureSet.FeatureCount(), 0);
        std::vector<uint64_t> ptsAboveMinByFeature(featureSet.FeatureCount(), 0);
        std::vector<std::vector<std::vector<double>>> strataElevBucketsByFeature(
            featureSet.FeatureCount(), std::vector<std::vector<double>>(numStrataBuckets));
        std::vector<std::vector<std::vector<double>>> intStrataIntBucketsByFeature(
            featureSet.FeatureCount(), std::vector<std::vector<double>>(intStrata.empty() ? 0 : intStrata.size() + 1));
        std::vector<std::vector<std::vector<double>>> spectralByFeature(
            featureSet.FeatureCount(), std::vector<std::vector<double>>(spectralSelection.channels.size()));
        std::vector<std::vector<std::vector<std::vector<double>>>> spectralStrataByFeature(
            enableRgbStrata ? featureSet.FeatureCount() : 0,
            std::vector<std::vector<std::vector<double>>>(
                spectralSelection.channels.size(), std::vector<std::vector<double>>(numStrataBuckets)));

        fusion::lidar::PointRecord pt;
        while (readNextPoint(pt)) {
            if (!isPointKept(pt)) continue;
            size_t featureIdx = featureSet.FindContaining(pt.x, pt.y);
            if (featureIdx == fusion::geom::PolygonFeatureSet::npos) {
                continue;
            }

            double h = pt.z;
            if (hasGround && !pt.synthetic) {
                auto gz = sampleGround(pt.x, pt.y);
                if (!gz) {
                    continue;
                }
                h -= groundTransform.Apply(*gz);
            }
            h = zTransform.Apply(h);

            totalPtsByFeature[featureIdx]++;
            if (enableExp) {
                pointsByFeature[featureIdx].push_back({pt.x, pt.y, h});
            }
            AssignToStrataBuckets(h, static_cast<double>(pt.intensity), strata, strataElevBucketsByFeature[featureIdx],
                                   intStrata, intStrataIntBucketsByFeature[featureIdx]);
            if (enableRgbStrata) {
                AssignToSpectralStrataBuckets(h, pt, strata, spectralSelection.channels, spectralStrataByFeature[featureIdx]);
            }
            if (h >= minHt) {
                heightsByFeature[featureIdx].push_back(h);
                intensitiesByFeature[featureIdx].push_back(static_cast<double>(pt.intensity));
                ptsAboveMinByFeature[featureIdx]++;
                for (size_t ch = 0; ch < spectralSelection.channels.size(); ++ch) {
                    spectralByFeature[featureIdx][ch].push_back(static_cast<double>(pt.*(spectralSelection.channels[ch].field)));
                }
            }
        }
        closeInput();

        outFile << "FeatureIndex,Label,TotalPoints,CanopyPoints,CanopyCoverPct";
        for (const auto& name : elevColNames) outFile << "," << name;
        outFile << ",ht_profile_area";
        for (const auto& name : intColNames) outFile << "," << name;
        WriteStrataHeader(outFile, numStrataBuckets, "stratum_");
        WriteStrataHeader(outFile, intStrata.empty() ? 0 : intStrata.size() + 1, "intstratum_");
        WriteSpectralHeader(outFile, spectralSelection.channels);
        if (enableRgbStrata) {
            WriteSpectralStrataHeader(outFile, numStrataBuckets, spectralSelection.channels);
        }
        if (enableExp) {
            for (const auto& name : expNames) {
                outFile << "," << name;
            }
        }
        outFile << "\n";

        for (size_t f = 0; f < featureSet.FeatureCount(); ++f) {
            CloudStatsRow row = ComputeCloudStats(
                std::move(heightsByFeature[f]), std::move(intensitiesByFeature[f]),
                totalPtsByFeature[f], ptsAboveMinByFeature[f],
                elevColNames.size(), intColNames.size(), sentinel);

            outFile << f << "," << featureSet.Label(f) << ",";
            WriteCloudStatsRow(outFile, row);
            bool featureEmpty = (totalPtsByFeature[f] == 0);
            WriteStrataColumns(outFile, strataElevBucketsByFeature[f], totalPtsByFeature[f], sentinel, featureEmpty);
            WriteStrataColumns(outFile, intStrataIntBucketsByFeature[f], totalPtsByFeature[f], sentinel, featureEmpty);
            WriteSpectralColumns(outFile, spectralSelection.channels, spectralByFeature[f], fullBundleColCount, sentinel, featureEmpty);
            if (enableRgbStrata) {
                WriteSpectralStrataColumns(outFile, spectralStrataByFeature[f], sentinel, featureEmpty);
            }
            if (enableExp) {
                fusion::metrics::ExperimentalMetricsResults expRes;
                if (!pointsByFeature[f].empty()) {
                    fusion::metrics::ExperimentalMetricsOptions opts;
                    opts.minHt = minHt;
                    opts.cellSize = cellSize;
                    opts.voxelSize = voxelSize;
                    expRes = fusion::metrics::ComputeExperimentalMetrics(pointsByFeature[f], opts);
                }
                auto expMap = fusion::metrics::GetExperimentalMetricsAsMap(expRes);
                for (const auto& name : expNames) {
                    outFile << "," << expMap[name];
                }
            }
            outFile << "\n";
        }

        outFile.close();
        std::cout << "[CloudMetrics] Successfully computed metrics for " << featureSet.FeatureCount() << " polygon feature(s).\n";
        if (hasGround) {
            std::cout << "[CloudMetrics] Height normalization applied using ground DEM.\n";
        }
        std::cout << "[CloudMetrics] Output written to: " << outputPath << "\n";
        return fusion::lidar::InputFileLog::Instance().FinishRun(0);
    }

    std::cout << "[CloudMetrics] Processing point cloud metrics for " << inputFiles.size() << " file(s)...\n";

    // /surfstats scratch grid: bins each point's height into a cols x rows
    // grid (same col/row indexing idiom gridmetrics uses), tracking each
    // cell's max height -- never written to disk, only used to feed
    // ComputeSurfaceStatsGrid/SummarizeSurfaceStats below.
    const auto& header = inputHeader;
    constexpr float kSurfNoValue = -3.0e38f; // private, reliably `==`-comparable marker -- see gridmetrics.cpp's identical use
    int surfCols = 1, surfRows = 1;
    std::vector<float> surfCellMax;
    if (enableSurfStats) {
        surfCols = static_cast<int>(std::ceil((header.maxX - header.minX) / cellSize));
        surfRows = static_cast<int>(std::ceil((header.maxY - header.minY) / cellSize));
        if (surfCols <= 0) surfCols = 1;
        if (surfRows <= 0) surfRows = 1;
        surfCellMax.assign(static_cast<size_t>(surfCols) * surfRows, kSurfNoValue);
    }

    std::vector<double> heights;
    std::vector<double> intensities;
    std::vector<fusion::metrics::Point3D> allPoints;
    std::vector<std::vector<double>> strataElevBuckets(numStrataBuckets);
    std::vector<std::vector<double>> intStrataIntBuckets(intStrata.empty() ? 0 : intStrata.size() + 1);
    std::vector<std::vector<double>> spectralValues(spectralSelection.channels.size());
    std::vector<std::vector<std::vector<double>>> spectralStrataBuckets(
        spectralSelection.channels.size(), std::vector<std::vector<double>>(numStrataBuckets));
    fusion::lidar::PointRecord pt;
    uint64_t totalPts = 0;
    uint64_t ptsAboveMin = 0;

    while (readNextPoint(pt)) {
        if (!isPointKept(pt)) continue;
        totalPts++;
        double h = pt.z;
        if (hasGround && !pt.synthetic) {
            auto gz = sampleGround(pt.x, pt.y);
            if (!gz) {
                continue;
            }
            h -= groundTransform.Apply(*gz);
        }
        h = zTransform.Apply(h);
        if (enableExp) {
            allPoints.push_back({pt.x, pt.y, h});
        }
        AssignToStrataBuckets(h, static_cast<double>(pt.intensity), strata, strataElevBuckets, intStrata, intStrataIntBuckets);
        if (enableRgbStrata) {
            AssignToSpectralStrataBuckets(h, pt, strata, spectralSelection.channels, spectralStrataBuckets);
        }
        if (enableSurfStats) {
            int col = static_cast<int>((pt.x - header.minX) / cellSize);
            int row = static_cast<int>((header.maxY - pt.y) / cellSize);
            if (col == surfCols && pt.x == header.maxX) col = surfCols - 1;
            if (row == surfRows && pt.y == header.minY) row = surfRows - 1;
            if (col >= 0 && col < surfCols && row >= 0 && row < surfRows) {
                float& cellMax = surfCellMax[static_cast<size_t>(row) * surfCols + col];
                cellMax = (cellMax == kSurfNoValue) ? static_cast<float>(h) : std::max(cellMax, static_cast<float>(h));
            }
        }
        if (h >= minHt) {
            heights.push_back(h);
            intensities.push_back(static_cast<double>(pt.intensity));
            ptsAboveMin++;
            for (size_t ch = 0; ch < spectralSelection.channels.size(); ++ch) {
                spectralValues[ch].push_back(static_cast<double>(pt.*(spectralSelection.channels[ch].field)));
            }
        }
    }
    closeInput();

    fusion::metrics::SurfaceStatsSummary surfSummary;
    if (enableSurfStats) {
        fusion::metrics::SurfaceStatsGrid surfGrid = fusion::metrics::ComputeSurfaceStatsGrid(
            surfCellMax, surfCols, surfRows, cellSize, kSurfNoValue);
        surfSummary = fusion::metrics::SummarizeSurfaceStats(surfGrid, surfCellMax, surfCols, surfRows, cellSize, kSurfNoValue);
    }

    CloudStatsRow row = ComputeCloudStats(
        std::move(heights), std::move(intensities), totalPts, ptsAboveMin,
        elevColNames.size(), intColNames.size(), sentinel);

    fusion::metrics::ExperimentalMetricsResults expRes;
    if (enableExp && !allPoints.empty()) {
        fusion::metrics::ExperimentalMetricsOptions opts;
        opts.minHt = minHt;
        opts.cellSize = cellSize;
        opts.voxelSize = voxelSize;
        expRes = fusion::metrics::ComputeExperimentalMetrics(allPoints, opts);
    }

    outFile << "Filename,TotalPoints,CanopyPoints,CanopyCoverPct";
    for (const auto& name : elevColNames) outFile << "," << name;
    outFile << ",ht_profile_area";
    for (const auto& name : intColNames) outFile << "," << name;
    WriteStrataHeader(outFile, numStrataBuckets, "stratum_");
    WriteStrataHeader(outFile, intStrata.empty() ? 0 : intStrata.size() + 1, "intstratum_");
    WriteSpectralHeader(outFile, spectralSelection.channels);
    if (enableRgbStrata) {
        WriteSpectralStrataHeader(outFile, numStrataBuckets, spectralSelection.channels);
    }
    if (enableSurfStats) {
        outFile << ",SurfaceAreaRatioMean,RoughnessMean,PlanimetricArea,SurfaceArea3D";
    }
    if (enableExp) {
        for (const auto& name : expNames) {
            outFile << "," << name;
        }
    }
    outFile << "\n";

    std::string fileLabel = (inputFiles.size() == 1)
        ? inputFiles[0].filename().string()
        : ("merged_" + std::to_string(inputFiles.size()) + "_files");

    outFile << fileLabel << ",";
    WriteCloudStatsRow(outFile, row);
    {
        bool cloudEmpty = (totalPts == 0);
        WriteStrataColumns(outFile, strataElevBuckets, totalPts, sentinel, cloudEmpty);
        WriteStrataColumns(outFile, intStrataIntBuckets, totalPts, sentinel, cloudEmpty);
        WriteSpectralColumns(outFile, spectralSelection.channels, spectralValues, fullBundleColCount, sentinel, cloudEmpty);
        if (enableRgbStrata) {
            WriteSpectralStrataColumns(outFile, spectralStrataBuckets, sentinel, cloudEmpty);
        }
    }

    if (enableSurfStats) {
        outFile << "," << surfSummary.surfaceAreaRatioMean << "," << surfSummary.roughnessMean
                << "," << surfSummary.planimetricArea << "," << surfSummary.surfaceArea3D;
    }

    if (enableExp) {
        auto expMap = fusion::metrics::GetExperimentalMetricsAsMap(expRes);
        for (const auto& name : expNames) {
            outFile << "," << expMap[name];
        }
    }
    outFile << "\n";
    outFile.close();

    std::cout << "[CloudMetrics] Successfully computed metrics (" << totalPts << " total points).\n";
    if (hasGround) {
        std::cout << "[CloudMetrics] Height normalization applied using ground DEM.\n";
    }
    if (enableExp) {
        std::cout << "[CloudMetrics] Experimental metrics calculated using cellSize=" << cellSize
                  << ", voxelSize=" << voxelSize << ".\n";
    }
    std::cout << "[CloudMetrics] Output written to: " << outputPath << "\n";

    return fusion::lidar::InputFileLog::Instance().FinishRun(0);
}
