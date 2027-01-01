#ifndef FUSION_LIDAR_LASPOINTCLOUD_H
#define FUSION_LIDAR_LASPOINTCLOUD_H

#include <string>
#include <vector>
#include <memory>
#include <optional>
#include <filesystem>
#include <cstdint>
#include <functional>

#include "fusion/crs/CoordRef.h"

namespace fusion::lidar {

struct PointRecord {
    double x{0.0};
    double y{0.0};
    double z{0.0};
    uint16_t intensity{0};
    uint8_t returnNumber{1};
    uint8_t numberOfReturns{1};
    uint8_t classification{0};
    int16_t scanAngle{0};
    uint16_t pointSourceID{0};
    double gpsTime{0.0};
    uint16_t red{0};
    uint16_t green{0};
    uint16_t blue{0};
    uint16_t nir{0};
    bool withheld{false};
    bool keypoint{false};
    bool synthetic{false};
    bool overlap{false};
    uint8_t scannerChannel{0};
};

struct LASHeaderInfo {
    uint64_t pointCount{0};
    double minX{0.0};
    double maxX{0.0};
    double minY{0.0};
    double maxY{0.0};
    double minZ{0.0};
    double maxZ{0.0};
    double xScaleFactor{0.001};
    double yScaleFactor{0.001};
    double zScaleFactor{0.001};
    double xOffset{0.0};
    double yOffset{0.0};
    double zOffset{0.0};
    uint8_t pointFormat{0};
    uint8_t versionMajor{1};
    uint8_t versionMinor{2};
    bool isCompressed{false};
    std::string systemID;
    std::string generatingSoftware;
    // OGC WKT coordinate system string, read from the "LASF_Projection"
    // VLR (record ID 2112), or from the extended VLR of the same name that
    // LAS 1.4 allows after the points -- empty if the file carries no WKT
    // (e.g. an older file using GeoTIFF keys instead).
    std::string projectionWKT;
    // Why the extended VLRs could not be searched for the WKT (they lie
    // outside the file, as when it was cut off). Empty when nothing is wrong.
    std::string projectionProblem;
    // The header's global encoding bit field. Bit 0 says whether GPS time
    // is adjusted standard GPS time (1) or GPS week time (0); bit 4 says the
    // coordinate system is stored as WKT. Readers such as lidR/rlas ignore
    // a WKT VLR unless bit 4 is set, so a writer that drops this field makes
    // its output look unprojected even though the WKT VLR is present.
    uint16_t globalEncoding{0};
    // GeoTIFF-key coordinate system VLRs ("LASF_Projection" record IDs
    // 34735/34736/34737), kept as raw bytes so a derived point cloud can
    // carry them through unchanged. Most LAS 1.0-1.3 files store their
    // coordinate system this way instead of as WKT.
    struct RawVLR {
        uint16_t recordID{0};
        std::string description;
        std::vector<uint8_t> data;
    };
    std::vector<RawVLR> geoKeyVLRs;

    // Set by LASReader::SetReprojection when the reader converts this file's
    // coordinates to another CRS. The min/max fields above, and projectionWKT,
    // then describe the new CRS (min/max as the smallest box that holds the
    // converted file extent, heights in the new height unit), and the
    // GeoTIFF-key records are cleared because they describe the old CRS. The
    // file's own extent, as stored in the file, is kept below. The scale
    // factors and offsets are the file's own and do not suit converted
    // coordinates; code that writes converted points must pick new ones.
    bool isReprojected{false};
    double nativeMinX{0.0};
    double nativeMaxX{0.0};
    double nativeMinY{0.0};
    double nativeMaxY{0.0};
    double nativeMinZ{0.0};
    double nativeMaxZ{0.0};
};

// What a reader should do about coordinate systems. Leave target empty to
// read coordinates as the file stores them.
struct Reprojection {
    // The CRS the caller wants coordinates in.
    fusion::crs::CoordRef target;

    // When not empty, used as every file's CRS in place of what its header
    // declares (the /incrs option). Also supplies a CRS for files that
    // declare none.
    fusion::crs::CoordRef sourceOverride;

    // Multiply heights by the ratio of the two height units when both are
    // known and differ (the default). False leaves heights as stored.
    bool convertHeights{true};

    bool IsActive() const { return !target.IsEmpty(); }
};

class LASReader {
public:
    LASReader();
    ~LASReader();

    LASReader(const LASReader&) = delete;
    LASReader& operator=(const LASReader&) = delete;
    LASReader(LASReader&&) noexcept;
    LASReader& operator=(LASReader&&) noexcept;

    bool Open(const std::filesystem::path& filePath);
    void Close();
    bool IsOpen() const;

    const LASHeaderInfo& GetHeader() const { return m_header; }
    uint64_t GetPointCount() const { return m_header.pointCount; }

    // Returns false at the end of the file and also when a point cannot be
    // read (a damaged or cut-off file). GetReadSummary() tells the two apart,
    // and the file is then listed as damaged in InputFileLog.
    bool ReadNextPoint(PointRecord& pt);
    void Rewind();

    // How the last pass over the file's points went. A point left out
    // because its coordinates could not be converted counts as read (see
    // ReprojectionFailures), and a pass over part of a COPC file is complete
    // when every chunk it needed was read, so neither is damage.
    struct ReadSummary {
        uint64_t pointsExpected{0}; // the header's point count
        uint64_t pointsRead{0};     // points decoded from the file
        bool isFinished{false};     // the pass reached the end, or a point that could not be read
        bool isPartial{false};      // only the chunks covering an extent were asked for
        bool isDamaged{false};      // a point, or the record that may hold the CRS, could not be read
        std::string message;        // the reason, when isDamaged
    };
    ReadSummary GetReadSummary() const;

    // False when the file is too short to hold the points its header states.
    // Looks only at the file's size and header, so a tool that does not read
    // the points can find cut-off files.
    bool IsFileLengthPlausible() const;

    // Makes this reader return coordinates in spec.target. Call after Open()
    // and before reading. The file's own CRS is spec.sourceOverride when
    // given, else what its header declares (see fusion/crs/LasCrs.h). A file
    // that declares nothing is read as already being in the target CRS; that
    // is not a failure, and message then says so, and InputFileLog names the
    // file. Returns false, with message saying why, when a conversion is
    // needed and PROJ cannot build one, and when the file is damaged where
    // its CRS may be stored (LASHeaderInfo::projectionProblem).
    // After a successful call GetHeader() describes the converted file (see
    // LASHeaderInfo::isReprojected). Points are converted in blocks as they
    // are read, so a file that needs no conversion costs nothing extra.
    bool SetReprojection(const Reprojection& spec, std::string& message);

    // The CRS this file's coordinates are stored in (what SetReprojection
    // used as the source); empty when unknown or SetReprojection was not called.
    const fusion::crs::CoordRef& SourceCrs() const;

    // True when reads convert coordinates.
    bool IsReprojecting() const;

    // Number of points left out of reads because PROJ could not convert them
    // (coordinates outside the area a projection is defined for).
    uint64_t ReprojectionFailures() const;

    // True if the opened file carries a valid COPC (Cloud Optimized Point
    // Cloud) info VLR -- detected at Open() time.
    bool IsCOPC() const;

    // Invokes callback once per point whose x/y falls in [minX,maxX] x
    // [minY,maxY]. When IsCOPC() is true, uses the file's own COPC chunk
    // index to seek (via laszip_seek_point) directly to the chunks that
    // overlap the extent, skipping chunks that don't -- for a non-COPC
    // file, falls back to a plain sequential read-and-filter over every
    // point (today's existing pattern, just wrapped behind the same call).
    // Rewinds the reader first, so it always scans from the start.
    // The extent is in the coordinates this reader returns, so after
    // SetReprojection it is in the target CRS.
    void ReadPointsInExtent(double minX, double minY, double maxX, double maxY,
                             const std::function<void(const PointRecord&)>& callback);

private:
    class Impl;

    void EndPass();
    void ReportToLog() const;

    std::unique_ptr<Impl> m_impl;
    LASHeaderInfo m_header;
};

class LASWriter {
public:
    LASWriter();
    ~LASWriter();

    LASWriter(const LASWriter&) = delete;
    LASWriter& operator=(const LASWriter&) = delete;

    bool Open(const std::filesystem::path& filePath, const LASHeaderInfo& header);
    bool WritePoint(const PointRecord& pt);
    void Close();

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace fusion::lidar

#endif // FUSION_LIDAR_LASPOINTCLOUD_H
