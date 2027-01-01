#include "fusion/lidar/LASPointCloud.h"
#include "fusion/lidar/COPCIndex.h"
#include "fusion/lidar/InputFileLog.h"
#include "fusion/crs/CoordTransform.h"
#include "fusion/crs/LasCrs.h"

#include <fstream>
#include <iostream>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>

#include <laszip/laszip_api.h>

namespace fusion::lidar {

// Reads via the vendored LASzip DLL API (deps/laszip_minimal), which handles
// both plain LAS and LASzip-compressed LAZ through the same laszip_open_reader
// call -- this replaces an earlier hand-rolled raw-struct parser that could
// only read uncompressed LAS and silently produced garbage on real LAZ input.
class LASReader::Impl {
public:
    laszip_POINTER handle{nullptr};
    laszip_header_struct* header{nullptr};
    laszip_point_struct* point{nullptr};
    uint64_t currentPointIndex{0};
    bool isCOPC{false};
    COPCIndex copcIndex;

    // Coordinate conversion (see LASReader::SetReprojection). transform is
    // null when reads return coordinates as stored. Converted points are
    // read ahead in blocks: PROJ converts a block of points far faster than
    // the same points one call at a time.
    static constexpr size_t kBlockSize = 4096;
    LASHeaderInfo nativeHeader;
    fusion::crs::CoordRef sourceCrs;
    const fusion::crs::CoordTransform* transform{nullptr};
    std::vector<PointRecord> block;
    size_t blockNext{0};
    uint64_t reprojectionFailures{0};

    // How the current pass over the points went (see LASReader::GetReadSummary).
    std::filesystem::path filePath;
    ReadSummary summary;
    bool isPassEnded{false};   // the sequential pass has been reported
    bool isReadFailed{false};  // the sequential pass cannot go on
    std::string failMessage;

    // Set when a conversion was asked for and the file declares no CRS.
    std::string note;

    // The reason LASzip gave for its last failure.
    std::string LastError() const {
        laszip_CHAR* err = nullptr;
        if (handle) {
            laszip_get_error(handle, &err);
        }
        return err ? std::string(err) : std::string("unknown");
    }

    // Starts a new pass at the first point.
    void StartPass(uint64_t pointsExpected) {
        summary = ReadSummary();
        summary.pointsExpected = pointsExpected;
        summary.isDamaged = !nativeHeader.projectionProblem.empty();
        summary.message = nativeHeader.projectionProblem;
        isPassEnded = false;
        isReadFailed = false;
        failMessage.clear();
    }

    void SetReadFailed() {
        isReadFailed = true;
        failMessage = LastError();
    }

    ~Impl() {
        CloseHandle();
    }

    void ResetReprojection() {
        sourceCrs = fusion::crs::CoordRef();
        note.clear();
        transform = nullptr;
        block.clear();
        blockNext = 0;
        reprojectionFailures = 0;
    }

    // Converts the points in place and removes any PROJ could not convert.
    static void ConvertPoints(const fusion::crs::CoordTransform& transform, std::vector<PointRecord>& points,
                              uint64_t& failureCount) {
        if (points.empty()) {
            return;
        }
        size_t failed = transform.Transform(&points[0].x, &points[0].y, &points[0].z, points.size(), sizeof(PointRecord));
        if (failed == 0) {
            return;
        }
        size_t kept = 0;
        for (size_t point_i = 0; point_i < points.size(); ++point_i) {
            if (std::isfinite(points[point_i].x) && std::isfinite(points[point_i].y)) {
                if (kept != point_i) {
                    points[kept] = points[point_i];
                }
                ++kept;
            }
        }
        points.resize(kept);
        failureCount += failed;
    }

    void CloseHandle() {
        if (handle) {
            laszip_close_reader(handle);
            laszip_destroy(handle);
            handle = nullptr;
        }
        header = nullptr;
        point = nullptr;
    }
};

LASReader::LASReader() : m_impl(std::make_unique<Impl>()) {}
LASReader::~LASReader() = default;

LASReader::LASReader(LASReader&&) noexcept = default;
LASReader& LASReader::operator=(LASReader&&) noexcept = default;

// Tells the run's input file log that this file could not be read at all.
static void ReportUnreadable(const std::filesystem::path& filePath, const std::string& message) {
    InputFileRecord record;
    record.path = filePath;
    record.status = InputFileStatus::Unreadable;
    record.message = message;
    InputFileLog::Instance().Report(record);
}

// Tells the run's input file log what is known about the open file: its
// extent and point count, and, after a pass, how many points were read.
void LASReader::ReportToLog() const {
    const ReadSummary& summary = m_impl->summary;
    InputFileRecord record;
    record.path = m_impl->filePath;
    record.status = summary.isDamaged ? InputFileStatus::Damaged : InputFileStatus::Ok;
    record.pointsExpected = summary.pointsExpected;
    record.pointsRead = summary.pointsRead;
    record.isReadAttempted = summary.isFinished;
    record.isPartialRead = summary.isPartial;
    record.hasExtent = true;
    record.isReprojected = m_header.isReprojected;
    record.minX = m_header.minX;
    record.minY = m_header.minY;
    record.maxX = m_header.maxX;
    record.maxY = m_header.maxY;
    record.message = summary.message;
    record.note = m_impl->note;
    InputFileLog::Instance().Report(record);
}

// Adds what is wrong with the extended VLRs, if anything, to a finished pass.
static void AddProjectionProblem(const LASHeaderInfo& header, LASReader::ReadSummary& summary) {
    if (header.projectionProblem.empty()) {
        return;
    }
    summary.isDamaged = true;
    summary.message += (summary.message.empty() ? "" : "; ") + header.projectionProblem;
}

// Ends a sequential pass, at the last point or at a failed read. Kept out of
// ReadNextPoint's per-point path: it runs once per pass.
void LASReader::EndPass() {
    if (m_impl->isPassEnded) {
        return;
    }
    ReadSummary summary;
    summary.pointsExpected = m_header.pointCount;
    summary.pointsRead = m_impl->currentPointIndex;
    summary.isFinished = true;
    summary.isDamaged = m_impl->isReadFailed;
    summary.message = m_impl->failMessage;
    AddProjectionProblem(m_header, summary);
    m_impl->summary = summary;
    m_impl->isPassEnded = true;
    ReportToLog();
}

LASReader::ReadSummary LASReader::GetReadSummary() const {
    ReadSummary summary = m_impl->summary;
    if (!summary.isFinished) {
        summary.pointsRead = m_impl->currentPointIndex;
    }
    return summary;
}

// Looks for the coordinate system WKT ("LASF_Projection", record ID 2112) in
// the extended VLRs, which LAS 1.4 stores after the points. Each has a 60-byte
// header: 2 reserved bytes, a 16-byte user ID, a 2-byte record ID, an 8-byte
// data length, and a 32-byte description. Every position is checked against
// the file's size before it is used, and problem says what does not fit.
static std::string ReadExtendedWkt(const std::filesystem::path& filePath, uint64_t firstRecord, uint32_t recordCount,
                                   std::string& problem) {
    constexpr uint64_t kRecordHeaderBytes = 60;
    constexpr uint64_t kMaxWktBytes = 16u * 1024u * 1024u;

    // 1. the records must start after the 375-byte LAS 1.4 header and inside the file
    std::error_code sizeError;
    uint64_t fileSize = std::filesystem::file_size(filePath, sizeError);
    std::ifstream in(filePath, std::ios::binary);
    if (sizeError || !in.is_open()) {
        problem = "the extended records after the points could not be read";
        return std::string();
    }

    // 2. step from record to record until the WKT is found
    uint64_t position = firstRecord;
    for (uint32_t record_i = 0; record_i < recordCount; ++record_i) {
        std::string place = "extended record " + std::to_string(record_i + 1) + " of " + std::to_string(recordCount)
                            + ", which may hold the coordinate system,";
        if (position < 375 || position > fileSize || fileSize - position < kRecordHeaderBytes) {
            problem = place + " lies outside the file (byte " + std::to_string(position) + " of "
                      + std::to_string(fileSize) + ")";
            return std::string();
        }
        char recordHeader[kRecordHeaderBytes];
        in.seekg(static_cast<std::streamoff>(position));
        in.read(recordHeader, sizeof(recordHeader));
        if (!in.good()) {
            problem = place + " could not be read";
            return std::string();
        }
        uint16_t recordID = 0;
        uint64_t dataLength = 0;
        std::memcpy(&recordID, recordHeader + 18, sizeof(recordID));
        std::memcpy(&dataLength, recordHeader + 20, sizeof(dataLength));
        uint64_t dataStart = position + kRecordHeaderBytes;
        if (dataLength > fileSize - dataStart) {
            problem = place + " runs past the end of the file";
            return std::string();
        }
        if (recordID == 2112 && std::strncmp(recordHeader + 2, "LASF_Projection", 16) == 0) {
            if (dataLength > kMaxWktBytes) {
                problem = place + " is too long to be a coordinate system";
                return std::string();
            }
            std::string wkt(static_cast<size_t>(dataLength), '\0');
            in.read(wkt.data(), static_cast<std::streamsize>(dataLength));
            if (!in.good()) {
                problem = place + " could not be read";
                return std::string();
            }
            wkt.resize(strnlen(wkt.c_str(), wkt.size()));
            return wkt;
        }
        position = dataStart + dataLength;
    }
    return std::string();
}

bool LASReader::Open(const std::filesystem::path& filePath) {
    Close();
    m_impl->ResetReprojection();
    m_impl->filePath = filePath;

    if (laszip_create(&m_impl->handle) != 0) {
        m_impl->handle = nullptr;
        ReportUnreadable(filePath, "the LASzip reader could not be created");
        return false;
    }

    laszip_BOOL isCompressed = 0;
    if (laszip_open_reader(m_impl->handle, filePath.string().c_str(), &isCompressed) != 0) {
        ReportUnreadable(filePath, m_impl->LastError());
        m_impl->CloseHandle();
        return false;
    }

    if (laszip_get_header_pointer(m_impl->handle, &m_impl->header) != 0 ||
        laszip_get_point_pointer(m_impl->handle, &m_impl->point) != 0) {
        ReportUnreadable(filePath, m_impl->LastError());
        m_impl->CloseHandle();
        return false;
    }

    const laszip_header_struct& h = *m_impl->header;

    m_header.versionMajor = h.version_major;
    m_header.versionMinor = h.version_minor;
    m_header.pointFormat = h.point_data_format;

    // Determine point count (LAS 1.4 64-bit field vs legacy 32-bit field)
    if (h.version_minor >= 4 || h.extended_number_of_point_records > 0) {
        m_header.pointCount = h.extended_number_of_point_records;
        if (m_header.pointCount == 0 && h.number_of_point_records > 0) {
            m_header.pointCount = h.number_of_point_records;
        }
    } else {
        m_header.pointCount = h.number_of_point_records;
    }

    m_header.minX = h.min_x;
    m_header.maxX = h.max_x;
    m_header.minY = h.min_y;
    m_header.maxY = h.max_y;
    m_header.minZ = h.min_z;
    m_header.maxZ = h.max_z;
    m_header.xScaleFactor = h.x_scale_factor;
    m_header.yScaleFactor = h.y_scale_factor;
    m_header.zScaleFactor = h.z_scale_factor;
    m_header.xOffset = h.x_offset;
    m_header.yOffset = h.y_offset;
    m_header.zOffset = h.z_offset;
    m_header.isCompressed = (isCompressed != 0);
    m_header.systemID = std::string(h.system_identifier, strnlen(h.system_identifier, 32));
    m_header.generatingSoftware = std::string(h.generating_software, strnlen(h.generating_software, 32));

    // Look for the OGC WKT coordinate system VLR ("LASF_Projection",
    // record ID 2112) so callers that write derived rasters (groundfilter,
    // returndensity) can carry the input point cloud's CRS through instead
    // of writing an unprojected GeoTIFF.
    // GeoTIFF-key VLRs (34735/34736/34737) are kept as raw bytes alongside
    // it, and the global encoding bits are kept too, so LASWriter can
    // reproduce the input's coordinate system and GPS time convention.
    m_header.globalEncoding = h.global_encoding;
    m_header.projectionWKT.clear();
    m_header.geoKeyVLRs.clear();
    for (laszip_U32 v = 0; v < h.number_of_variable_length_records; ++v) {
        const laszip_vlr_struct& vlr = h.vlrs[v];
        if (std::strncmp(vlr.user_id, "LASF_Projection", 16) != 0 || !vlr.data) continue;

        if (vlr.record_id == 2112 && m_header.projectionWKT.empty()) {
            const char* wkt = reinterpret_cast<const char*>(vlr.data);
            m_header.projectionWKT.assign(wkt, strnlen(wkt, vlr.record_length_after_header));
        } else if (vlr.record_id == 34735 || vlr.record_id == 34736 || vlr.record_id == 34737) {
            LASHeaderInfo::RawVLR raw;
            raw.recordID = vlr.record_id;
            raw.description.assign(vlr.description, strnlen(vlr.description, 32));
            raw.data.assign(vlr.data, vlr.data + vlr.record_length_after_header);
            m_header.geoKeyVLRs.push_back(std::move(raw));
        }
    }

    // LAS 1.4 also allows the WKT in an extended VLR after the points.
    m_header.projectionProblem.clear();
    if (m_header.projectionWKT.empty() && h.version_minor >= 4 && h.number_of_extended_variable_length_records > 0) {
        m_header.projectionWKT = ReadExtendedWkt(filePath, h.start_of_first_extended_variable_length_record,
                                                 h.number_of_extended_variable_length_records,
                                                 m_header.projectionProblem);
    }

    m_impl->currentPointIndex = 0;
    m_impl->nativeHeader = m_header;

    m_impl->isCOPC = COPCIndex::IsCOPCFile(filePath);
    if (m_impl->isCOPC) {
        // An index that does not list every point (a cut-off file) would hide
        // the missing ones, so such a file is read from start to end instead.
        m_impl->isCOPC = m_impl->copcIndex.ReadIndex(filePath) &&
                         m_impl->copcIndex.PointCount() == m_header.pointCount;
    }

    m_impl->StartPass(m_header.pointCount);
    ReportToLog();
    return true;
}

void LASReader::Close() {
    if (m_impl) {
        m_impl->CloseHandle();
        m_impl->ResetReprojection();
    }
    m_header = {};
}

bool LASReader::IsFileLengthPlausible() const {
    if (!IsOpen()) {
        return false;
    }
    std::error_code sizeError;
    uint64_t fileSize = std::filesystem::file_size(m_impl->filePath, sizeError);
    if (sizeError) {
        return false;
    }

    // 1. where the points start, read from the file itself (bytes 96 to 99 of
    //    the header): LASzip's copy leaves out its own header record
    std::ifstream in(m_impl->filePath, std::ios::binary);
    uint32_t pointStart = 0;
    in.seekg(96);
    in.read(reinterpret_cast<char*>(&pointStart), sizeof(pointStart));
    if (!in.good()) {
        return false;
    }
    if (!m_header.isCompressed) {
        return pointStart + m_header.pointCount * m_impl->header->point_data_record_length <= fileSize;
    }

    // 2. compressed: the first 8 bytes of the point data say where the table
    //    that follows the last point starts (-1 when the writer could not go
    //    back to fill it in, which says nothing about the length)
    if (m_header.pointCount == 0) {
        return true;
    }
    in.seekg(static_cast<std::streamoff>(pointStart));
    int64_t tableStart = 0;
    in.read(reinterpret_cast<char*>(&tableStart), sizeof(tableStart));
    if (!in.good()) {
        return false;
    }
    return tableStart == -1 || (tableStart > 0 && static_cast<uint64_t>(tableStart) < fileSize);
}

bool LASReader::IsOpen() const {
    return (m_impl && m_impl->handle != nullptr);
}

// Maps the point laszip_read_point() just decoded into m_impl->point onto
// a PointRecord. Shared by ReadNextPoint's plain sequential walk and
// ReadPointsInExtent's chunk-seeking COPC path so the field mapping can't
// drift between the two.
static void DecodePointRecord(const laszip_point_struct& p, const LASHeaderInfo& header, PointRecord& pt) {
    pt.x = (p.X * header.xScaleFactor) + header.xOffset;
    pt.y = (p.Y * header.yScaleFactor) + header.yOffset;
    pt.z = (p.Z * header.zScaleFactor) + header.zOffset;
    pt.intensity = p.intensity;
    pt.pointSourceID = p.point_source_ID;
    pt.gpsTime = p.gps_time;
    pt.red = p.rgb[0];
    pt.green = p.rgb[1];
    pt.blue = p.rgb[2];
    pt.nir = p.rgb[3];

    if (header.pointFormat >= 6) { // LAS 1.4 Point Formats 6 to 10 -- extended fields
        pt.returnNumber = p.extended_return_number;
        pt.numberOfReturns = p.extended_number_of_returns;
        pt.classification = p.extended_classification;
        pt.scanAngle = p.extended_scan_angle;
        pt.scannerChannel = p.extended_scanner_channel;
        pt.synthetic = (p.extended_classification_flags & 0x01) != 0;
        pt.keypoint = (p.extended_classification_flags & 0x02) != 0;
        pt.withheld = (p.extended_classification_flags & 0x04) != 0;
        pt.overlap = (p.extended_classification_flags & 0x08) != 0;
    } else { // Legacy LAS Formats 0 to 5
        pt.returnNumber = p.return_number;
        pt.numberOfReturns = p.number_of_returns;
        pt.classification = p.classification;
        pt.scanAngle = p.scan_angle_rank;
        pt.scannerChannel = 0;
        pt.synthetic = (p.synthetic_flag != 0);
        pt.keypoint = (p.keypoint_flag != 0);
        pt.withheld = (p.withheld_flag != 0);
        pt.overlap = false;
    }
}

bool LASReader::ReadNextPoint(PointRecord& pt) {
    if (!IsOpen()) {
        return false;
    }

    // 1. coordinates as stored: one point per call
    if (m_impl->transform == nullptr) {
        if (m_impl->currentPointIndex >= m_header.pointCount || m_impl->isReadFailed) {
            EndPass();
            return false;
        }
        if (laszip_read_point(m_impl->handle) != 0) {
            m_impl->SetReadFailed();
            EndPass();
            return false;
        }
        DecodePointRecord(*m_impl->point, m_header, pt);
        m_impl->currentPointIndex++;
        return true;
    }

    // 2. converted coordinates: serve from the block, refilling it when empty.
    //    A block can come back empty when every point in it failed to
    //    convert, so keep reading until there is a point or the file ends.
    while (m_impl->blockNext >= m_impl->block.size()) {
        m_impl->block.clear();
        m_impl->blockNext = 0;
        if (m_impl->currentPointIndex >= m_header.pointCount || m_impl->isReadFailed) {
            EndPass();
            return false;
        }
        uint64_t remaining = m_header.pointCount - m_impl->currentPointIndex;
        size_t wanted = static_cast<size_t>((std::min)(static_cast<uint64_t>(Impl::kBlockSize), remaining));
        m_impl->block.resize(wanted);
        size_t decoded = 0;
        for (size_t point_i = 0; point_i < wanted; ++point_i) {
            //  - the points already in the block are still handed out
            if (laszip_read_point(m_impl->handle) != 0) {
                m_impl->SetReadFailed();
                EndPass();
                break;
            }
            DecodePointRecord(*m_impl->point, m_header, m_impl->block[decoded]);
            ++decoded;
            m_impl->currentPointIndex++;
        }
        m_impl->block.resize(decoded);
        if (decoded == 0) {
            return false;
        }
        Impl::ConvertPoints(*m_impl->transform, m_impl->block, m_impl->reprojectionFailures);
    }
    pt = m_impl->block[m_impl->blockNext++];
    return true;
}

bool LASReader::SetReprojection(const Reprojection& spec, std::string& message) {
    message.clear();
    if (!IsOpen()) {
        message = "no file is open";
        return false;
    }

    // 1. start from the file as stored, so a second call replaces the first
    m_header = m_impl->nativeHeader;
    m_impl->ResetReprojection();
    Rewind();
    if (!spec.IsActive()) {
        return true;
    }

    // 2. the file's own CRS: the override, else what the header declares
    fusion::crs::CoordRef source = spec.sourceOverride;
    if (source.IsEmpty()) {
        std::string problem;
        source = fusion::crs::CrsFromLasHeader(m_impl->nativeHeader, problem);
        if (source.IsEmpty() && !m_impl->nativeHeader.projectionProblem.empty()) {
            // the file may declare a CRS that the damage hides, so its
            // coordinates cannot be taken as anything
            message = "its coordinate system is unknown because " + m_impl->nativeHeader.projectionProblem
                      + "; give /incrs to say what it is";
            return false;
        }
        if (source.IsEmpty()) {
            message = "declares no usable coordinate system, so its coordinates are taken as already in the output CRS";
            if (!problem.empty()) {
                message += " (" + problem + ")";
            }
            m_impl->note = message;
            ReportToLog(); // names the file
            return true;
        }
    }
    m_impl->sourceCrs = source;

    // 3. heights are only converted when asked; otherwise the target
    //    is given the source's height unit so the transform leaves them alone
    fusion::crs::CoordRef target = spec.target;
    if (!spec.convertHeights) {
        target.SetZUnit(source.ZUnit());
    }
    const fusion::crs::CoordTransform& transform = fusion::crs::CoordTransform::Get(source, target);
    if (!transform.IsValid()) {
        message = transform.Error();
        return false;
    }
    if (transform.IsIdentity()) {
        return true;
    }

    // 4. the header's extent in the new coordinates
    const LASHeaderInfo& native = m_impl->nativeHeader;
    double minX = native.minX;
    double minY = native.minY;
    double maxX = native.maxX;
    double maxY = native.maxY;
    if (!transform.TransformExtent(native.minX, native.minY, native.maxX, native.maxY, minX, minY, maxX, maxY)) {
        message = "the file's extent could not be converted to the output CRS";
        return false;
    }
    m_header.minX = minX;
    m_header.minY = minY;
    m_header.maxX = maxX;
    m_header.maxY = maxY;
    if (transform.NeedsZConversion()) {
        m_header.minZ = native.minZ * transform.ZFactor();
        m_header.maxZ = native.maxZ * transform.ZFactor();
    }

    // 5. the header now describes the converted file
    m_header.isReprojected = true;
    m_header.nativeMinX = native.minX;
    m_header.nativeMaxX = native.maxX;
    m_header.nativeMinY = native.minY;
    m_header.nativeMaxY = native.maxY;
    m_header.nativeMinZ = native.minZ;
    m_header.nativeMaxZ = native.maxZ;
    if (transform.NeedsHorizontal()) {
        m_header.projectionWKT = target.WKT();
        m_header.geoKeyVLRs.clear();
        m_header.globalEncoding |= 0x0010; // bit 4: the coordinate system is WKT
    }

    m_impl->transform = &transform;
    ReportToLog(); // the extent is now in the output CRS
    return true;
}

const fusion::crs::CoordRef& LASReader::SourceCrs() const {
    return m_impl->sourceCrs;
}

bool LASReader::IsReprojecting() const {
    return m_impl && m_impl->transform != nullptr;
}

uint64_t LASReader::ReprojectionFailures() const {
    return m_impl ? m_impl->reprojectionFailures : 0;
}

bool LASReader::IsCOPC() const {
    return m_impl && m_impl->isCOPC;
}

void LASReader::ReadPointsInExtent(double minX, double minY, double maxX, double maxY,
                                    const std::function<void(const PointRecord&)>& callback) {
    if (!IsOpen()) {
        return;
    }

    if (m_impl->isCOPC) {
        // Query only the chunks whose own bounds overlap the extent, and
        // seek straight to each one's starting point index -- laszip_seek_
        // point() already knows how to jump to any point index inside a
        // LAZ file's chunk table, so no manual byte-offset handling is
        // needed here. A chunk's own bounds are a bounding box, so points
        // inside a partially-overlapping chunk still need the exact x/y
        // filter below.
        //
        // After SetReprojection the extent is in the converted coordinates
        // and the chunk index is in the file's own, so the extent is first
        // converted back to a box in the file's coordinates; each chunk's
        // points are converted before the exact filter.
        double chunkMinX = minX;
        double chunkMinY = minY;
        double chunkMaxX = maxX;
        double chunkMaxY = maxY;
        bool canQueryChunks = true;
        if (m_impl->transform != nullptr) {
            const fusion::crs::CoordTransform& inverse = fusion::crs::CoordTransform::Get(
                m_impl->transform->Destination(), m_impl->transform->Source());
            canQueryChunks = inverse.IsValid()
                             && inverse.TransformExtent(minX, minY, maxX, maxY, chunkMinX, chunkMinY, chunkMaxX, chunkMaxY);
        }
        if (canQueryChunks) {
            auto chunks = m_impl->copcIndex.QueryChunks(chunkMinX, chunkMinY, chunkMaxX, chunkMaxY);
            std::vector<PointRecord> chunkPoints;
            PointRecord pt;
            uint64_t pointsWanted = 0;
            uint64_t pointsDecoded = 0;
            std::string readError;
            for (const auto& chunk : chunks) {
                pointsWanted += static_cast<uint64_t>((std::max)(chunk.pointCount, 0));
                if (laszip_seek_point(m_impl->handle, static_cast<laszip_I64>(chunk.startingPointIndex)) != 0) {
                    readError = m_impl->LastError();
                    continue;
                }
                chunkPoints.clear();
                for (int32_t i = 0; i < chunk.pointCount; ++i) {
                    if (laszip_read_point(m_impl->handle) != 0) {
                        readError = m_impl->LastError();
                        break;
                    }
                    DecodePointRecord(*m_impl->point, m_header, pt);
                    chunkPoints.push_back(pt);
                }
                pointsDecoded += chunkPoints.size();
                if (m_impl->transform != nullptr) {
                    Impl::ConvertPoints(*m_impl->transform, chunkPoints, m_impl->reprojectionFailures);
                }
                for (const PointRecord& chunkPoint : chunkPoints) {
                    if (chunkPoint.x >= minX && chunkPoint.x <= maxX && chunkPoint.y >= minY && chunkPoint.y <= maxY) {
                        callback(chunkPoint);
                    }
                }
            }

            // Report the pass. Chunks that do not overlap the extent are
            // skipped on purpose, so only a chunk that could not be read in
            // full counts as damage.
            ReadSummary summary;
            summary.pointsExpected = m_header.pointCount;
            summary.pointsRead = pointsDecoded;
            summary.isFinished = true;
            summary.isPartial = pointsWanted < m_header.pointCount;
            summary.isDamaged = pointsDecoded < pointsWanted;
            if (summary.isDamaged) {
                summary.message = std::to_string(pointsDecoded) + " of the " + std::to_string(pointsWanted)
                                  + " points needed could be read: " + readError;
            }
            AddProjectionProblem(m_header, summary);

            // Leave the reader positioned at a defined, reusable state for any
            // caller that follows with a plain ReadNextPoint() loop.
            Rewind();
            m_impl->summary = summary;
            ReportToLog();
            return;
        }
        // the extent could not be converted back: use the sequential read below
    }

    // Non-COPC fallback: today's plain sequential read, filtered inline.
    Rewind();
    PointRecord pt;
    while (ReadNextPoint(pt)) {
        if (pt.x >= minX && pt.x <= maxX && pt.y >= minY && pt.y <= maxY) {
            callback(pt);
        }
    }
}

void LASReader::Rewind() {
    if (IsOpen()) {
        m_impl->StartPass(m_header.pointCount);
        if (laszip_seek_point(m_impl->handle, 0) != 0 && m_header.pointCount > 0) {
            m_impl->SetReadFailed();
        }
        m_impl->currentPointIndex = 0;
        m_impl->block.clear();
        m_impl->blockNext = 0;
    }
}


// Writes via the same vendored LASzip DLL API the reader uses. An earlier
// version of this class hand-rolled raw LAS point structs and wrote them
// through a plain std::ofstream; that path stamped the header's declared
// pointDataFormat (e.g. 1, 2, 3) while always writing the 20-byte Format-0
// record layout underneath, and never compressed .laz output. Routing every
// write through laszip_write_point makes the on-disk record match whatever
// point_data_format is set on the header (the per-format record length
// below must still be set explicitly -- laszip does not infer it), and
// compression follows naturally from the `compress` flag passed to
// laszip_open_writer.
class LASWriter::Impl {
public:
    laszip_POINTER handle{nullptr};
    laszip_point_struct* point{nullptr};
    uint64_t pointCount{0};
    bool isFormat6Plus{false};
    double xScaleFactor{0.001}, yScaleFactor{0.001}, zScaleFactor{0.001};
    double xOffset{0.0}, yOffset{0.0}, zOffset{0.0};

    ~Impl() {
        CloseHandle();
    }

    void CloseHandle() {
        if (handle) {
            laszip_close_writer(handle);
            laszip_destroy(handle);
            handle = nullptr;
        }
        point = nullptr;
    }
};

LASWriter::LASWriter() : m_impl(std::make_unique<Impl>()) {}
LASWriter::~LASWriter() = default;

bool LASWriter::Open(const std::filesystem::path& filePath, const LASHeaderInfo& headerInfo) {
    Close();

    if (laszip_create(&m_impl->handle) != 0) {
        m_impl->handle = nullptr;
        return false;
    }

    laszip_header_struct hdr;
    std::memset(&hdr, 0, sizeof(hdr));

    m_impl->isFormat6Plus = (headerInfo.versionMinor >= 4 || headerInfo.pointFormat >= 6);

    if (m_impl->isFormat6Plus) {
        hdr.version_major = 1;
        hdr.version_minor = 4;
        hdr.header_size = 375;
        hdr.offset_to_point_data = 375;
        uint8_t requestedFormat = (headerInfo.pointFormat >= 6) ? headerInfo.pointFormat : 6;
        // Formats 9 and 10 carry mandatory waveform-packet fields that
        // PointRecord does not hold -- write the nearest format without
        // waveform data instead of claiming a format whose required fields
        // would always be empty.
        if (requestedFormat == 9) requestedFormat = 6;
        if (requestedFormat == 10) requestedFormat = 8;
        hdr.point_data_format = requestedFormat;
        switch (requestedFormat) {
            case 8:  hdr.point_data_record_length = 38; break;
            case 7:  hdr.point_data_record_length = 36; break;
            default: hdr.point_data_record_length = 30; break; // format 6
        }
    } else {
        hdr.version_major = 1;
        hdr.version_minor = 2;
        hdr.header_size = 227;
        hdr.offset_to_point_data = 227;
        uint8_t requestedFormat = headerInfo.pointFormat;
        if (requestedFormat == 4) requestedFormat = 1;
        if (requestedFormat == 5) requestedFormat = 3;
        hdr.point_data_format = requestedFormat;
        switch (requestedFormat) {
            case 3:  hdr.point_data_record_length = 34; break;
            case 2:  hdr.point_data_record_length = 26; break;
            case 1:  hdr.point_data_record_length = 28; break;
            default: hdr.point_data_record_length = 20; break; // format 0
        }
    }

    hdr.x_scale_factor = (headerInfo.xScaleFactor != 0.0) ? headerInfo.xScaleFactor : 0.001;
    hdr.y_scale_factor = (headerInfo.yScaleFactor != 0.0) ? headerInfo.yScaleFactor : 0.001;
    hdr.z_scale_factor = (headerInfo.zScaleFactor != 0.0) ? headerInfo.zScaleFactor : 0.001;
    hdr.x_offset = headerInfo.xOffset;
    hdr.y_offset = headerInfo.yOffset;
    hdr.z_offset = headerInfo.zOffset;
    hdr.max_x = headerInfo.maxX;
    hdr.min_x = headerInfo.minX;
    hdr.max_y = headerInfo.maxY;
    hdr.min_y = headerInfo.minY;
    hdr.max_z = headerInfo.maxZ;
    hdr.min_z = headerInfo.minZ;

    if (!headerInfo.systemID.empty()) {
        std::strncpy(hdr.system_identifier, headerInfo.systemID.c_str(), sizeof(hdr.system_identifier) - 1);
    }
    std::strncpy(hdr.generating_software, "FUSION2", sizeof(hdr.generating_software) - 1);

    // Global encoding: carry bit 0 (GPS time type) through from the input so
    // point timestamps keep their meaning. Set bit 4 (WKT) whenever a WKT
    // VLR is written and either the input set it or the output is LAS 1.4
    // (where the spec requires it) -- without bit 4, readers such as
    // lidR/rlas ignore the WKT VLR and treat the file as unprojected.
    // Waveform bits (1-2) are never carried, since no waveform data is written.
    const bool writeWKT = !headerInfo.projectionWKT.empty();
    hdr.global_encoding = headerInfo.globalEncoding & 0x0001;
    if (writeWKT && (m_impl->isFormat6Plus || (headerInfo.globalEncoding & 0x0010))) {
        hdr.global_encoding |= 0x0010;
    }

    if (laszip_set_header(m_impl->handle, &hdr) != 0) {
        m_impl->CloseHandle();
        return false;
    }

    // Write OGC WKT coordinate system VLR ("LASF_Projection", record ID 2112)
    // when present, so derived point clouds (e.g. tile clips in the batch
    // pipeline) retain the CRS instead of becoming unprojected.
    if (writeWKT) {
        laszip_add_vlr(m_impl->handle,
                       "LASF_Projection",
                       2112,
                       static_cast<laszip_U16>(headerInfo.projectionWKT.size() + 1),
                       "OGC Coordinate System WKT",
                       reinterpret_cast<const laszip_U8*>(headerInfo.projectionWKT.c_str()));
    }

    // Write GeoTIFF-key coordinate system VLRs unchanged. A LAS 1.4 output
    // with a WKT VLR skips them, since the spec disallows GeoTIFF keys
    // alongside WKT there; otherwise they are the only coordinate system
    // record the input had, and dropping them would leave it unprojected.
    if (!(m_impl->isFormat6Plus && writeWKT)) {
        for (const auto& raw : headerInfo.geoKeyVLRs) {
            laszip_add_vlr(m_impl->handle,
                           "LASF_Projection",
                           raw.recordID,
                           static_cast<laszip_U16>(raw.data.size()),
                           raw.description.c_str(),
                           raw.data.data());
        }
    }

    m_impl->xScaleFactor = hdr.x_scale_factor;
    m_impl->yScaleFactor = hdr.y_scale_factor;
    m_impl->zScaleFactor = hdr.z_scale_factor;
    m_impl->xOffset = hdr.x_offset;
    m_impl->yOffset = hdr.y_offset;
    m_impl->zOffset = hdr.z_offset;

    std::string ext = filePath.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    laszip_BOOL compress = (ext == ".laz") ? 1 : 0;

    if (laszip_open_writer(m_impl->handle, filePath.string().c_str(), compress) != 0) {
        laszip_CHAR* err = nullptr;
        laszip_get_error(m_impl->handle, &err);
        std::cerr << "LASWriter::Open failed for " << filePath << ": " << (err ? err : "unknown") << "\n";
        m_impl->CloseHandle();
        return false;
    }

    if (laszip_get_point_pointer(m_impl->handle, &m_impl->point) != 0) {
        m_impl->CloseHandle();
        return false;
    }

    m_impl->pointCount = 0;
    return true;
}

bool LASWriter::WritePoint(const PointRecord& pt) {
    if (!m_impl->handle || !m_impl->point) return false;

    laszip_point_struct& p = *m_impl->point;
    std::memset(&p, 0, sizeof(p));

    p.X = static_cast<laszip_I32>(std::llround((pt.x - m_impl->xOffset) / m_impl->xScaleFactor));
    p.Y = static_cast<laszip_I32>(std::llround((pt.y - m_impl->yOffset) / m_impl->yScaleFactor));
    p.Z = static_cast<laszip_I32>(std::llround((pt.z - m_impl->zOffset) / m_impl->zScaleFactor));
    p.intensity = pt.intensity;
    p.point_source_ID = pt.pointSourceID;
    p.gps_time = pt.gpsTime;
    p.rgb[0] = pt.red;
    p.rgb[1] = pt.green;
    p.rgb[2] = pt.blue;
    p.rgb[3] = pt.nir;

    if (m_impl->isFormat6Plus) { // LAS 1.4 Point Formats 6 to 10 -- extended fields
        p.extended_return_number = pt.returnNumber & 0x0F;
        p.extended_number_of_returns = pt.numberOfReturns & 0x0F;
        p.extended_classification = pt.classification;
        p.extended_scan_angle = pt.scanAngle;
        p.extended_scanner_channel = pt.scannerChannel & 0x03;
        p.extended_classification_flags = (pt.synthetic ? 0x01 : 0) |
                                           (pt.keypoint ? 0x02 : 0) |
                                           (pt.withheld ? 0x04 : 0) |
                                           (pt.overlap ? 0x08 : 0);

        // LASzip's format 6-10 compressor also reads the legacy
        // classification and flag bits, and produces a corrupt LAZ stream
        // (readers hit end-of-file after a few dozen points) when they
        // disagree with the extended fields. The memset above clears them
        // and also clears extended_point_type, which is the flag that makes
        // laszip_write_point verify the two agree -- so both are restored
        // here: extended_point_type re-enables LASzip's own check, and the
        // legacy fields mirror the extended ones the way LASlib fills them
        // (legacy classification is 0 for classes above 31, which do not
        // fit in its 5 bits; return counts are capped at 7; the scan angle
        // is converted from 0.006-degree steps to whole degrees).
        p.extended_point_type = 1;
        p.classification = (pt.classification < 32) ? pt.classification : 0;
        p.synthetic_flag = pt.synthetic ? 1 : 0;
        p.keypoint_flag = pt.keypoint ? 1 : 0;
        p.withheld_flag = pt.withheld ? 1 : 0;
        p.return_number = (std::min)(pt.returnNumber & 0x0F, 7);
        p.number_of_returns = (std::min)(pt.numberOfReturns & 0x0F, 7);
        p.scan_angle_rank = static_cast<laszip_I8>(std::clamp<long>(std::lround(pt.scanAngle * 0.006), -90, 90));
    } else { // Legacy LAS Formats 0 to 5
        p.return_number = pt.returnNumber & 0x07;
        p.number_of_returns = pt.numberOfReturns & 0x07;
        p.classification = pt.classification & 0x1F;
        p.synthetic_flag = pt.synthetic ? 1 : 0;
        p.keypoint_flag = pt.keypoint ? 1 : 0;
        p.withheld_flag = pt.withheld ? 1 : 0;
        p.scan_angle_rank = static_cast<laszip_I8>(std::clamp<int16_t>(pt.scanAngle, -128, 127));
    }

    if (laszip_write_point(m_impl->handle) != 0) {
        return false;
    }
    // laszip_update_inventory accumulates one point's worth of running
    // count/bounding-box state per call -- it must be invoked once per
    // point written (calling it only once at Close() undercounted, since it
    // is not itself a summary/finalize step).
    laszip_update_inventory(m_impl->handle);

    m_impl->pointCount++;
    return true;
}

void LASWriter::Close() {
    if (m_impl && m_impl->handle) {
        m_impl->CloseHandle();
    }
}

} // namespace fusion::lidar

