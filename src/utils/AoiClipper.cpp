// std includes must come before GDAL headers to avoid windows.h macro pollution
#include <filesystem>
#include <string>
#include <vector>
#include <chrono>
#include <ctime>
#include <sstream>
#include <system_error>

#include "AoiClipper.hpp"

#pragma warning(push)
#pragma warning(disable : 4251 26812)
#include <gdal_priv.h>
#include <gdal_utils.h>
#include <ogrsf_frmts.h>
#include <cpl_error.h>
#pragma warning(pop)

#include "LazuliLogger.hpp"

namespace lazuli {

namespace fs = std::filesystem;

// ─── helpers ──────────────────────────────────────────────────────────────────

static std::string makeTimestamp()
{
    auto now = std::chrono::system_clock::now();
    auto t   = std::chrono::system_clock::to_time_t(now);
    tm buf{};
    localtime_s(&buf, &t);
    char stamp[20];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &buf);
    return std::string(stamp);
}

// ─── public interface ─────────────────────────────────────────────────────────

void AoiClipper::run(const std::vector<OGRGeometry*>& clipPolys,
                     const fs::path& outFolder)
{
    if (clipPolys.empty()) return;

    LazuliLogger& log = LazuliLogger::getLogger();
    log.logMessage("AOI Clip: clipping raster outputs to polygon boundary...");

    // Create a temp directory for the cutline GPKG and warped intermediates
    fs::path tempDir = outFolder / "tmp_aoiclip";
    std::error_code ec;
    fs::create_directories(tempDir, ec);
    if (ec) {
        log.logWarning("AOI Clip: could not create temp directory; skipping.");
        return;
    }

    fs::path cutlineGpkg = _writeCutlineGpkg(clipPolys, tempDir);
    if (cutlineGpkg.empty()) {
        log.logWarning("AOI Clip: could not write cutline GeoPackage; skipping.");
        fs::remove_all(tempDir, ec);
        return;
    }

    // Collect all .tif files under the output folder (recursive), skipping temp dir
    std::vector<fs::path> tifFiles;
    for (const auto& entry : fs::recursive_directory_iterator(outFolder, ec)) {
        if (ec) break;
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() != ".tif") continue;
        if (entry.path().parent_path() == tempDir) continue;
        tifFiles.push_back(entry.path());
    }

    int clipped = 0;
    int failed  = 0;
    for (const fs::path& tif : tifFiles) {
        if (_clipTif(tif, cutlineGpkg)) {
            ++clipped;
        } else {
            ++failed;
            log.logWarning("AOI Clip: failed to clip " + tif.filename().string());
        }
    }

    fs::remove_all(tempDir, ec);

    log.logMessage("AOI Clip: " + std::to_string(clipped) + " raster(s) clipped" +
                   (failed > 0 ? ", " + std::to_string(failed) + " failed" : "") + ".");
}

// ─── private helpers ──────────────────────────────────────────────────────────

fs::path AoiClipper::_writeCutlineGpkg(const std::vector<OGRGeometry*>& polys,
                                        const fs::path& tempDir)
{
    if (polys.empty()) return {};

    GDALAllRegister();
    GDALDriver* driver = GetGDALDriverManager()->GetDriverByName("GPKG");
    if (!driver) return {};

    fs::path gpkgPath = tempDir / ("cutline_" + makeTimestamp() + ".gpkg");

    GDALDataset* ds = driver->Create(gpkgPath.string().c_str(), 0, 0, 0, GDT_Unknown, nullptr);
    if (!ds) return {};

    // Use the SRS from the first polygon that has one
    OGRSpatialReference* srs = nullptr;
    for (const OGRGeometry* g : polys) {
        if (g && g->getSpatialReference()) {
            srs = g->getSpatialReference()->Clone();
            break;
        }
    }

    OGRLayer* layer = ds->CreateLayer("cutline", srs, wkbPolygon, nullptr);
    if (srs) srs->Release();
    if (!layer) { GDALClose(ds); return {}; }

    // Write each polygon as a separate feature — GDALWarp treats multiple
    // cutline features as a union, which is exactly what we want.
    for (const OGRGeometry* g : polys) {
        if (!g) continue;
        OGRFeature* feat = OGRFeature::CreateFeature(layer->GetLayerDefn());
        feat->SetGeometry(const_cast<OGRGeometry*>(g));
        layer->CreateFeature(feat);
        OGRFeature::DestroyFeature(feat);
    }

    GDALClose(ds);
    return gpkgPath;
}

bool AoiClipper::_clipTif(const fs::path& tifPath,
                            const fs::path& cutlineGpkg)
{
    fs::path tempOut = tifPath.parent_path() / (tifPath.stem().string() + "_clip_tmp.tif");

    // Store string copies so c_str() pointers remain valid for the lifetime of warpArgs
    std::string cutlineStr = cutlineGpkg.string();

    std::vector<const char*> warpArgs = {
        "-cutline",        cutlineStr.c_str(),
        "-cl",             "cutline",
        "-crop_to_cutline",
        "-co",             "COMPRESS=DEFLATE",
        "-co",             "TILED=YES",
        nullptr
    };

    GDALWarpAppOptions* opts = GDALWarpAppOptionsNew(
        const_cast<char**>(warpArgs.data()), nullptr);
    if (!opts) return false;

    GDALDataset* srcDs = static_cast<GDALDataset*>(
        GDALOpen(tifPath.string().c_str(), GA_ReadOnly));
    if (!srcDs) {
        GDALWarpAppOptionsFree(opts);
        return false;
    }

    int err = CE_None;
    GDALDatasetH srcArr[2] = { static_cast<GDALDatasetH>(srcDs), nullptr };
    GDALDataset* dstDs = static_cast<GDALDataset*>(
        GDALWarp(tempOut.string().c_str(), nullptr, 1, srcArr, opts, &err));

    GDALWarpAppOptionsFree(opts);
    GDALClose(srcDs);

    if (!dstDs || err != CE_None) {
        if (dstDs) GDALClose(dstDs);
        std::error_code ec;
        fs::remove(tempOut, ec);
        return false;
    }
    GDALClose(dstDs);

    // Atomically replace the original with the clipped version
    std::error_code ec;
    fs::rename(tempOut, tifPath, ec);
    if (ec) {
        fs::copy_file(tempOut, tifPath, fs::copy_options::overwrite_existing, ec);
        fs::remove(tempOut, ec);
        return !ec;
    }
    return true;
}

} // namespace lazuli
