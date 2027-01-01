#ifndef FUSION_RASTER_GDALRASTER_H
#define FUSION_RASTER_GDALRASTER_H

#include <string>
#include <vector>
#include <memory>
#include <optional>
#include <filesystem>
#include <cstdint>
#include <cmath>

class GDALDataset;
class GDALRasterBand;

namespace fusion::crs { class CoordTransform; }

namespace fusion::raster {

enum class SampleMethod {
    Nearest,
    Bilinear
};

enum class OutputMode {
    SingleBand,
    MultiBand
};

struct RasterInfo {
    int width{0};
    int height{0};
    int numBands{0};
    double originX{0.0};
    double originY{0.0};
    double pixelWidth{1.0};
    double pixelHeight{1.0};
    double minX{0.0};
    double maxX{0.0};
    double minY{0.0};
    double maxY{0.0};
    double noDataValue{-9999.0};
    bool hasNoData{false};
    std::string projectionWKT;
};

// Map coordinates of the centre of pixel (col, row), counting rows down
// from the top edge (originY). pixelHeight is stored as a positive size,
// so Y decreases as the row number grows.
double PixelCentreX(const RasterInfo& info, int col);
double PixelCentreY(const RasterInfo& info, int row);

// Makes a band's missing-data marking safe to test with ==. A raster whose
// missing value is NaN (or has none declared) cannot be tested that way,
// because NaN == NaN is false, so such pixels would be read as real
// heights. Every NaN pixel is set to the raster's finite missing value, or
// to -9999 when the raster's missing value is NaN. Returns the finite
// missing value that now marks missing pixels; use it in place of
// RasterInfo::noDataValue.
inline double NormalizeNoData(std::vector<float>& values, double noDataValue) {
    double finiteNoData = std::isfinite(noDataValue) ? noDataValue : -9999.0;
    const float finiteNoDataF = static_cast<float>(finiteNoData);
    for (float& value : values) {
        if (std::isnan(value)) {
            value = finiteNoDataF;
        }
    }
    return finiteNoData;
}

class GDALRaster {
public:
    GDALRaster();
    ~GDALRaster();

    GDALRaster(const GDALRaster&) = delete;
    GDALRaster& operator=(const GDALRaster&) = delete;
    GDALRaster(GDALRaster&&) noexcept;
    GDALRaster& operator=(GDALRaster&&) noexcept;

    bool Open(const std::filesystem::path& filePath, bool readWrite = false);

    bool Create(const std::filesystem::path& filePath,
                int width, int height, int numBands = 1,
                const std::string& dataType = "Float32",
                const std::string& driverName = "GTiff",
                const std::string& projectionWKT = "",
                const double* geotransform = nullptr,
                double noDataValue = -9999.0);

    // Returns false when something written to this raster did not reach the
    // file: a failed WriteBandData() or SetCellValue(), or an error GDAL
    // reports only when it writes its remaining pixels at closing time.
    bool Close();
    bool IsOpen() const;

    const RasterInfo& GetInfo() const { return m_info; }
    int GetWidth() const { return m_info.width; }
    int GetHeight() const { return m_info.height; }
    int GetNumBands() const { return m_info.numBands; }
    double GetNoDataValue() const { return m_info.noDataValue; }

    std::optional<double> GetElevation(double x, double y, SampleMethod method = SampleMethod::Bilinear, int band = 1) const;
    std::optional<double> GetCellValue(int col, int row, int band = 1) const;

    // The band's in-memory copy, read from the file on first use; nullptr
    // when the band cannot be read. It holds the cache window (see
    // GetCacheWindow: the whole raster unless SetCacheWindow was called),
    // width * height values, row by row. Values are as stored: the caller
    // handles the NoData value.
    const float* GetCachedBandData(int band = 1) const;

    // The block of pixels the in-memory copy covers
    struct CacheWindow {
        int colOffset{0};
        int rowOffset{0};
        int width{0};
        int height{0};
    };

    // Limits the in-memory copy of each band to the block of pixels starting
    // at (colOffset, rowOffset), cols wide and rows high, clamped to the
    // raster, so a run that samples only part of a large raster (the ground
    // model under one tile) reads only that part. Call it after Open() and
    // before a band is first read; returns false if the raster is not open,
    // a band is already in memory, or the block misses the raster. A cell
    // outside the block is read from the file on its own when asked for, so
    // every value is the same as with the whole band in memory.
    bool SetCacheWindow(int colOffset, int rowOffset, int cols, int rows);

    // SetCacheWindow for the block of pixels under a map extent, plus
    // marginCells pixels on every side (bilinear sampling reads one pixel
    // past the point's own; two keeps every neighbor inside the block)
    bool SetCacheWindowForExtent(double minX, double minY, double maxX, double maxY, int marginCells = 2);

    // The cache window: the whole raster unless SetCacheWindow was called
    CacheWindow GetCacheWindow() const;

    // The inverse of the raster's geotransform (map x, y to column, row)
    const double* GetInverseGeotransform() const;
    bool SetCellValue(int col, int row, double value, int band = 1);

    bool SetBandDescription(int band, const std::string& description);
    std::string GetBandDescription(int band) const;

    bool ReadBandData(int band, std::vector<float>& buffer) const;
    bool ReadBandWindow(int band, int xOffset, int yOffset, int xSize, int ySize, std::vector<float>& buffer) const;
    bool WriteBandData(int band, const std::vector<float>& buffer);

    static bool BuildVRT(const std::filesystem::path& outputVRTPath,
                        const std::vector<std::filesystem::path>& inputRasterPaths,
                        bool relativePaths = true);

    // Mosaics every raster file directly inside inputDir (.tif, .tiff, .img,
    // .asc, .bil, .dtm; not recursive) into one VRT file at outputVRTPath,
    // with absolute source paths. Returns false when the folder holds no
    // raster file.
    // The raster files BuildVRTFromDirectory would mosaic, sorted, with
    // absolute paths; empty when inputDir is not a folder or holds none.
    static std::vector<std::filesystem::path> ListRasterFiles(const std::filesystem::path& inputDir);

    static bool BuildVRTFromDirectory(const std::filesystem::path& inputDir,
                                      const std::filesystem::path& outputVRTPath);

    static bool MergeVRTToGeoTIFF(const std::filesystem::path& vrtPath,
                                 const std::filesystem::path& outputGeoTIFFPath,
                                 const std::string& compressOption = "LZW");

    static bool ConvertToCOG(const std::filesystem::path& inputRasterPath,
                            const std::filesystem::path& outputCOGPath,
                            const std::string& compressOption = "DEFLATE");

    // Crops a raster down to [minX,maxX] x [minY,maxY] in the raster's own
    // georeferenced coordinates. Used to trim a buffered tile raster back to
    // its core (unbuffered) extent before it's used downstream or mosaicked.
    static bool CropToExtent(const std::filesystem::path& inputRasterPath,
                            const std::filesystem::path& outputRasterPath,
                            double minX, double minY, double maxX, double maxY);

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
    RasterInfo m_info;

    // Populates the in-memory cache for the given (1-based) band, via a
    // single bulk RasterIO read of the cache window, if it isn't already
    // cached. GetCellValue uses this instead of issuing one RasterIO call
    // per cell -- see GDALRaster.cpp for why. Returns false if the band
    // can't be cached (raster not open, band out of range, or the read
    // itself fails).
    bool EnsureBandCached(int bandIdx) const;

    // Reads one cell from the file (a cell outside the cache window); safe
    // to call from several threads at once
    std::optional<float> ReadCellFromFile(int col, int row, int bandIdx) const;
};

// Bilinear sampling of band 1 of a raster, for the many-millions-of-calls
// case such as subtracting a ground raster from every pixel of a 1 ft DSM.
// Sample(x, y) returns exactly what GetElevation(x, y, SampleMethod::Bilinear)
// returns: it computes the same pixel position with the same arithmetic,
// but reads the four neighboring cells directly from the band's in-memory
// copy instead of through GetCellValue(), whose per-call checks dominated
// the time. When a neighbor is NoData, or the band could not be read, it
// calls GetElevation() itself, so edges and gaps behave as before.
class BilinearSampler {
public:
    explicit BilinearSampler(const GDALRaster& raster);

    // Makes Sample() take x and y in another CRS than the raster's. Each
    // point is converted with pointsToRaster (from the CRS of the points to
    // the raster's own CRS) before the lookup, and the sampled value is
    // multiplied by valueFactor (raster height unit to the points' height
    // unit). The raster itself is not resampled. pointsToRaster must outlive
    // the sampler (CoordTransform::Get keeps its objects for the whole run).
    // A point that cannot be converted returns no value.
    void SetPointConversion(const fusion::crs::CoordTransform* pointsToRaster, double valueFactor);

    std::optional<double> Sample(double x, double y) const;

private:
    // the lookup at x and y already in the raster's own CRS
    std::optional<double> SampleInRasterCrs(double x, double y) const;

    const fusion::crs::CoordTransform* m_pointsToRaster = nullptr;
    double m_valueFactor = 1.0;
    const GDALRaster* m_raster;
    const float* m_values;
    const double* m_inverseGeotransform;
    int m_width;
    int m_height;
    bool m_hasNoData;
    double m_noDataValue;
    GDALRaster::CacheWindow m_window;   // the block m_values holds
};

// Bilinear sampling of band 1 of a source raster (such as a 15 ft DTM) at
// every pixel center of a target grid (such as a 1 ft DSM), row by row.
// When neither raster is rotated, a pixel's source column position depends
// only on its target column, and its source row position only on its target
// row, so the column terms are computed once per target column and the row
// terms once per row (SetRow), leaving four reads and a blend per pixel.
// Sample(col) returns exactly what GetElevation(PixelCentreX(target, col),
// PixelCentreY(target, row), SampleMethod::Bilinear) returns, NoData
// neighbors and edges included. For rotated rasters it uses BilinearSampler.
class GridBilinearSampler {
public:
    GridBilinearSampler(const GDALRaster& source, const RasterInfo& targetInfo);

    // For a target grid in another CRS than the source raster: each target
    // pixel center is converted to the source's CRS, and the sampled value is
    // multiplied by valueFactor (see BilinearSampler::SetPointConversion).
    // The source is then read point by point.
    void SetPointConversion(const fusion::crs::CoordTransform* targetToSource, double valueFactor);

    // Prepares the row terms for one target row; call before Sample()
    void SetRow(int targetRow);

    std::optional<double> Sample(int targetCol) const;

private:
    // where one target column (or row) falls in the source raster
    struct AxisTerms {
        bool isInRange = false;   // within one cell of the source raster
        int index0 = 0;           // first neighbor, clamped to the raster
        int index1 = 0;           // second neighbor, clamped to the raster
        double weight = 0.0;      // weight of the second neighbor
        bool isInWindow = false;  // both neighbors inside the in-memory window
        int local0 = 0;           // first neighbor, counted from the window's edge
        int local1 = 0;           // second neighbor, counted from the window's edge
    };

    // the terms GetElevation() derives from one position (column or row),
    // with the neighbors' places in the in-memory window [windowOffset,
    // windowOffset + windowSize)
    static AxisTerms TermsFor(double position, int size, int windowOffset, int windowSize);

    const GDALRaster* m_source;
    BilinearSampler m_fallback;
    const float* m_values;
    int m_width;
    int m_height;
    bool m_hasNoData;
    double m_noDataValue;
    bool m_isSeparable;
    GDALRaster::CacheWindow m_window;   // the block m_values holds
    RasterInfo m_targetInfo;
    std::vector<double> m_targetX;
    std::vector<AxisTerms> m_colTerms;
    AxisTerms m_rowTerms;
    double m_targetY = 0.0;
};

} // namespace fusion::raster

#endif // FUSION_RASTER_GDALRASTER_H
