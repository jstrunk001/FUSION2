// std includes before GDAL to avoid windows.h macro pollution
#include <algorithm>
#include <array>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "VrtWriter.hpp"
#include "LazuliLogger.hpp"

#pragma warning(push)
#pragma warning(disable : 4251 26812)
#include <gdal_priv.h>
#include <gdal_utils.h>
#include <cpl_error.h>
#pragma warning(pop)

namespace lazuli {

namespace fs = std::filesystem;

bool VrtWriter::writeMosaicVrt(const fs::path& vrtPath, const fs::path& tifDir)
{
    if (!fs::exists(tifDir)) {
        return false;
    }

    std::vector<fs::path> tifPaths;
    for (const auto& entry : fs::directory_iterator(tifDir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".tif") {
            tifPaths.push_back(entry.path());
        }
    }
    std::sort(tifPaths.begin(), tifPaths.end());

    // Emit even for single-file directories so the VRT filename is stable
    // regardless of how many tiles the run actually produced (matters for
    // small / debug runs where only one tile had points).
    if (tifPaths.empty()) {
        return false;
    }

    // Build null-terminated C-string array for GDALBuildVRT
    std::vector<std::string> pathStrs;
    std::vector<const char*> pathCStrs;
    pathStrs.reserve(tifPaths.size());
    pathCStrs.reserve(tifPaths.size() + 1);
    for (const auto& p : tifPaths) {
        pathStrs.push_back(p.string());
        pathCStrs.push_back(pathStrs.back().c_str());
    }
    pathCStrs.push_back(nullptr);

    // Ensure clean overwrite — GDALBuildVRT has no -overwrite switch; delete any
    // existing file first.
    std::error_code ec;
    std::filesystem::remove(vrtPath, ec);

    // Mosaic is GDALBuildVRT's default — pass no options.
    GDALDatasetH hVRT = GDALBuildVRT(vrtPath.string().c_str(),
                                     (int)pathStrs.size(), nullptr,
                                     const_cast<char**>(pathCStrs.data()),
                                     nullptr, nullptr);

    if (!hVRT) {
        LazuliLogger::getLogger().logWarning("VrtWriter: failed to create mosaic VRT: " + vrtPath.string());
        return false;
    }

    GDALClose(hVRT);
    return true;
}

bool VrtWriter::writeMultibandVrt(
    const fs::path& vrtPath,
    const std::vector<std::pair<std::string, fs::path>>& bands,
    const std::array<std::string, 3>& rgbBandNames)
{
    // Filter to bands whose source files actually exist on disk
    std::vector<std::pair<std::string, fs::path>> valid;
    valid.reserve(bands.size());
    for (const auto& b : bands) {
        if (fs::exists(b.second)) {
            valid.push_back(b);
        }
    }

    if (valid.size() < 2) {
        return false;
    }

    std::vector<std::string> pathStrs;
    std::vector<const char*> pathCStrs;
    pathStrs.reserve(valid.size());
    pathCStrs.reserve(valid.size() + 1);
    for (const auto& b : valid) {
        pathStrs.push_back(b.second.string());
        pathCStrs.push_back(pathStrs.back().c_str());
    }
    pathCStrs.push_back(nullptr);

    // Ensure clean overwrite — GDALBuildVRT has no -overwrite switch.
    std::error_code ec;
    std::filesystem::remove(vrtPath, ec);

    // -separate: each source file becomes its own band. Do NOT add -overwrite
    // (not a valid GDALBuildVRT option); an invalid option causes OptionsNew
    // to return NULL, which silently drops -separate and produces a mosaic VRT.
    const char* args[] = { "-separate", nullptr };
    GDALBuildVRTOptions* opts = GDALBuildVRTOptionsNew(const_cast<char**>(args), nullptr);
    if (!opts) {
        LazuliLogger::getLogger().logWarning("VrtWriter: GDALBuildVRTOptionsNew failed for multiband VRT: " + vrtPath.string());
        return false;
    }
    GDALDatasetH hVRT = GDALBuildVRT(vrtPath.string().c_str(),
                                     (int)pathStrs.size(), nullptr,
                                     const_cast<char**>(pathCStrs.data()),
                                     opts, nullptr);
    GDALBuildVRTOptionsFree(opts);

    if (!hVRT) {
        LazuliLogger::getLogger().logWarning("VrtWriter: failed to create multiband VRT: " + vrtPath.string());
        return false;
    }

    // Set per-band descriptions so QGIS/ArcGIS band lists show readable names
    GDALDataset* ds = static_cast<GDALDataset*>(hVRT);
    for (int i = 0; i < (int)valid.size(); ++i) {
        GDALRasterBand* band = ds->GetRasterBand(i + 1);
        if (band) {
            band->SetDescription(valid[i].first.c_str());
        }
    }

    // Optional: tag R/G/B bands so the VRT opens as a color composite by default.
    // Only applies if all three names resolve; partial RGB assignments are skipped
    // (they confuse QGIS/ArcGIS default renderers more than helping).
    const bool wantRgb = !rgbBandNames[0].empty() && !rgbBandNames[1].empty() && !rgbBandNames[2].empty();
    if (wantRgb) {
        std::array<int, 3> rgbIdx = { -1, -1, -1 };
        for (int i = 0; i < (int)valid.size(); ++i) {
            for (int c = 0; c < 3; ++c) {
                if (rgbIdx[c] == -1 && valid[i].first == rgbBandNames[c]) {
                    rgbIdx[c] = i + 1; // GDAL bands are 1-indexed
                }
            }
        }
        if (rgbIdx[0] != -1 && rgbIdx[1] != -1 && rgbIdx[2] != -1) {
            const GDALColorInterp interps[3] = { GCI_RedBand, GCI_GreenBand, GCI_BlueBand };
            for (int c = 0; c < 3; ++c) {
                GDALRasterBand* band = ds->GetRasterBand(rgbIdx[c]);
                if (band) {
                    band->SetColorInterpretation(interps[c]);
                }
            }
        }
    }

    GDALClose(hVRT);
    return true;
}

} // namespace lazuli
