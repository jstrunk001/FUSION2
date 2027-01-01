#ifndef FUSION_RASTER_SURFACEREADER_H
#define FUSION_RASTER_SURFACEREADER_H

#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/CrsOptions.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/crs/CoordRef.h"
#include "fusion/crs/CoordTransform.h"
#include "fusion/raster/GDALRaster.h"

#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

// Reads one band of a height raster (a ground model or a canopy surface) in
// the coordinate system the user asked for, whatever system the file is in.
// Every tool whose input is a raster can use it in place of GDALRaster::Open
// and ReadBandData:
//
//     // 1. register the options (before parser.Parse)
//     fusion::raster::RegisterRasterCrsOptions(parser);
//
//     // 2. read them and open the raster
//     fusion::raster::SurfaceReader::Options readOptions;
//     std::string error;
//     if (!fusion::raster::ReadRasterCrsOptions(parser, readOptions, error)) { ...print error, return 1... }
//     readOptions.zTransform = fusion::cli::ZTransform::FromParser(parser);
//     fusion::raster::SurfaceReader surface;
//     if (!surface.Open(path, readOptions, error)) { ...print error, return 1... }
//     surface.PrintMessages("[ToolName]");
//
//     // 3. size, position, and WKT of the grid the values are on
//     const fusion::raster::RasterInfo& info = surface.GetInfo();
//
//     // 4. the values; a missing pixel holds info.noDataValue, always finite
//     std::vector<float> heights;
//     surface.ReadAll(heights);      // or ReadWindow() for part of a large raster
//
// What is done to the values, in this order:
//   a. Resampling, when the horizontal systems differ: once, bilinear, from
//      the stored pixels straight to the output grid. Compute slope, height
//      summaries, tree tops and so on from the result; never resample those.
//   b. Height units: multiplied by the unit ratio (feet to meters, say) when
//      both units are known and differ, unless /noautoz is given. Vertical
//      datums are not shifted.
//   c. /zmult and /zshift, when Options::zTransform is set.
//
// With no /outcrs (and no targetGrid) nothing is resampled or rescaled, and
// the pixels come back exactly as GDALRaster::ReadBandData gives them, except
// that NaN and infinite pixels are returned as missing.
//
// The output grid of a converted raster is the one gdalwarp picks: its
// upper left corner is the corner of the converted extent, and its square
// cells keep the number of pixels along the raster's diagonal. /outcellsize
// gives the cell size instead, and the grid then starts at a multiple of it.
//
// Missing pixels when resampling (the rule gdalwarp uses): an output cell is
// missing when its center falls outside the raster or in a missing pixel;
// otherwise the missing ones among its four neighbors are left out and the
// weights of the others are scaled up to sum to 1.
//
// Memory: Open reads only the header. ReadWindow holds the window asked for
// (4 bytes per cell) plus, per thread, the block of source pixels under one
// chunk of at most 256 x 256 cells. ReadAll therefore needs 4 bytes per
// output cell, not a second copy of the source.

namespace fusion::raster {

class SurfaceReader {
public:
    struct Options {
        // /outcrs, /incrs and /noautoz (dtmCrs is not used here; a tool with
        // a second raster passes it as crs.inCrs of that raster's reader)
        fusion::cli::CrsOptions crs;

        // Cell size of a converted raster; 0 picks it from the source
        double outCellSize{0.0};

        // Applied last, after any height unit conversion
        fusion::cli::ZTransform zTransform;

        // When set, the raster is always sampled at the cell centers of this
        // grid (only its size, origin and pixel sizes are used), which is in
        // crs.outCrs, or in the raster's own system when outCrs is empty.
        // Use it to bring a second raster onto the first one's grid.
        bool hasTargetGrid{false};
        RasterInfo targetGrid;

        int band{1};

        // Threads used for resampling
        int numThreads{4};
    };

    // Opens the raster and decides the output grid. Returns false with a
    // message in error when the file cannot be read or converted.
    bool Open(const std::filesystem::path& path, const Options& options, std::string& error);

    // The grid the values are returned on. noDataValue is finite, and
    // projectionWKT is the output system.
    const RasterInfo& GetInfo() const { return m_info; }
    float NoData() const { return static_cast<float>(m_info.noDataValue); }

    // The system the values are in; empty when neither the file nor the
    // options say.
    const fusion::crs::CoordRef& GetCrs() const { return m_crs; }

    // True when pixels are resampled onto another grid
    bool IsResampled() const { return m_isResampled; }

    // True when pixels are resampled or their height unit is changed
    bool IsConverted() const { return m_isResampled || m_heightFactor != 1.0; }

    // The factor that changes the height unit (1 when nothing is changed)
    double HeightFactor() const { return m_heightFactor; }

    // One line on what is converted (empty when nothing is), and a warning
    // such as "the raster declares no coordinate system" (often empty).
    const std::string& Message() const { return m_message; }
    const std::string& Warning() const { return m_warning; }

    // Prints both, the first after the tool's tag, such as "[TopoMetrics]"
    void PrintMessages(const std::string& toolTag) const;

    // Reads a block of the output grid, row by row. The block must lie
    // inside the grid. Returns false when the file cannot be read.
    bool ReadWindow(int colOffset, int rowOffset, int cols, int rows, std::vector<float>& values);
    bool ReadAll(std::vector<float>& values);

private:
    bool ChooseOutputGrid(const fusion::crs::CoordTransform& sourceToTarget, std::string& error);
    void SourcePositionsOfRow(int colOffset, int row, int cols, std::vector<double>& sourceCol, std::vector<double>& sourceRow) const;
    void ToSourcePixels(std::vector<double>& x, std::vector<double>& y) const;
    bool ResampleChunk(int colOffset, int rowOffset, int cols, int rows, float* out, size_t outStride);
    bool ReadSource(int colOffset, int rowOffset, int cols, int rows, std::vector<float>& values);

    GDALRaster m_source;
    std::mutex m_sourceMutex;   // a GDAL file is read by one thread at a time
    Options m_options;
    RasterInfo m_info;
    fusion::crs::CoordRef m_crs;
    const fusion::crs::CoordTransform* m_targetToSource{nullptr};
    bool m_isResampled{false};
    double m_heightFactor{1.0};
    int m_chunkSize{256};
    std::string m_message;
    std::string m_warning;
};

// Registers /outcrs, /incrs, /noautoz and /outcellsize with wording for a
// tool that reads a raster. secondRasterOption names an option that gives a
// second raster ("reference"); /dtmcrs, its coordinate system, is then
// registered too.
void RegisterRasterCrsOptions(fusion::cli::ArgumentParser& parser, const std::string& secondRasterOption = "");

// Reads those options into options.crs and options.outCellSize.
bool ReadRasterCrsOptions(const fusion::cli::ArgumentParser& parser, SurfaceReader::Options& options, std::string& error);

// True when two grids have the same size, origin and pixel size (to a
// millionth of a pixel), so their cells can be compared one for one.
bool IsSameGrid(const RasterInfo& first, const RasterInfo& second);

} // namespace fusion::raster

#endif // FUSION_RASTER_SURFACEREADER_H
