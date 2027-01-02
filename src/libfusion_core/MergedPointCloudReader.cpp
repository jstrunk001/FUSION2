#include "fusion/lidar/MergedPointCloudReader.h"

#include <algorithm>
#include <limits>
#include <map>

namespace fusion::lidar {

MergedPointCloudReader::MergedPointCloudReader() = default;
MergedPointCloudReader::~MergedPointCloudReader() = default;

MergedPointCloudReader::MergedPointCloudReader(MergedPointCloudReader&&) noexcept = default;
MergedPointCloudReader& MergedPointCloudReader::operator=(MergedPointCloudReader&&) noexcept = default;

bool MergedPointCloudReader::Open(const std::vector<std::filesystem::path>& files) {
    std::string ignoredMessage;
    return Open(files, Reprojection(), ignoredMessage);
}

bool MergedPointCloudReader::Open(const std::vector<std::filesystem::path>& files, const Reprojection& spec,
                                  std::string& message) {
    Close();
    message.clear();
    m_reprojection = spec;

    // one line per kind of message, with how many files it applies to
    std::map<std::string, int> fileCountByMessage;

    if (files.empty()) {
        return false;
    }

    // Peek each file's header (open, read header, close) to synthesize a
    // combined header spanning every file -- callers that size an output
    // grid from GetHeader() before iterating (canopymodel, groundfilter,
    // returndensity) need the full input set's extent, not just the first
    // file's.
    LASHeaderInfo merged;
    merged.minX = (std::numeric_limits<double>::max)();
    merged.minY = (std::numeric_limits<double>::max)();
    merged.minZ = (std::numeric_limits<double>::max)();
    merged.maxX = std::numeric_limits<double>::lowest();
    merged.maxY = std::numeric_limits<double>::lowest();
    merged.maxZ = std::numeric_limits<double>::lowest();

    bool anyCompressed = false;
    bool first = true;

    // A file that cannot be opened is left out, and InputFileLog names it;
    // the set opens as long as one file can be read.
    std::vector<std::filesystem::path> readableFiles;
    std::vector<uint8_t> pointFormats;
    for (const auto& file : files) {
        LASReader peek;
        if (!peek.Open(file)) {
            continue;
        }
        readableFiles.push_back(file);
        std::string fileMessage;
        if (!peek.SetReprojection(spec, fileMessage)) {
            message = file.string() + ": " + fileMessage;
            return false;
        }
        if (!fileMessage.empty()) {
            ++fileCountByMessage[fileMessage];
        }
        const LASHeaderInfo& h = peek.GetHeader();
        pointFormats.push_back(h.pointFormat);

        if (first) {
            merged.xScaleFactor = h.xScaleFactor;
            merged.yScaleFactor = h.yScaleFactor;
            merged.zScaleFactor = h.zScaleFactor;
            merged.xOffset = h.xOffset;
            merged.yOffset = h.yOffset;
            merged.zOffset = h.zOffset;
            merged.pointFormat = h.pointFormat;
            merged.versionMajor = h.versionMajor;
            merged.versionMinor = h.versionMinor;
            merged.systemID = h.systemID;
            merged.generatingSoftware = h.generatingSoftware;
            merged.projectionWKT = h.projectionWKT;
            merged.globalEncoding = h.globalEncoding;
            merged.geoKeyVLRs = h.geoKeyVLRs;
            first = false;
        }

        merged.pointCount += h.pointCount;
        merged.minX = (std::min)(merged.minX, h.minX);
        merged.minY = (std::min)(merged.minY, h.minY);
        merged.minZ = (std::min)(merged.minZ, h.minZ);
        merged.maxX = (std::max)(merged.maxX, h.maxX);
        merged.maxY = (std::max)(merged.maxY, h.maxY);
        merged.maxZ = (std::max)(merged.maxZ, h.maxZ);
        anyCompressed = anyCompressed || h.isCompressed;

        // the files' own extents, for callers that want them
        if (h.isReprojected) {
            double ownMinX = h.nativeMinX, ownMaxX = h.nativeMaxX;
            double ownMinY = h.nativeMinY, ownMaxY = h.nativeMaxY;
            double ownMinZ = h.nativeMinZ, ownMaxZ = h.nativeMaxZ;
            if (!merged.isReprojected) {
                merged.nativeMinX = ownMinX; merged.nativeMaxX = ownMaxX;
                merged.nativeMinY = ownMinY; merged.nativeMaxY = ownMaxY;
                merged.nativeMinZ = ownMinZ; merged.nativeMaxZ = ownMaxZ;
            } else {
                merged.nativeMinX = (std::min)(merged.nativeMinX, ownMinX);
                merged.nativeMaxX = (std::max)(merged.nativeMaxX, ownMaxX);
                merged.nativeMinY = (std::min)(merged.nativeMinY, ownMinY);
                merged.nativeMaxY = (std::max)(merged.nativeMaxY, ownMaxY);
                merged.nativeMinZ = (std::min)(merged.nativeMinZ, ownMinZ);
                merged.nativeMaxZ = (std::max)(merged.nativeMaxZ, ownMaxZ);
            }
            merged.isReprojected = true;
        }
    }

    if (readableFiles.empty()) {
        return false;
    }

    // With a target CRS the merged header is in that CRS, whichever files
    // needed converting, so every output carries one consistent CRS.
    if (spec.IsActive()) {
        merged.projectionWKT = spec.target.WKT();
        merged.geoKeyVLRs.clear();
        merged.globalEncoding |= 0x0010; // bit 4: the coordinate system is WKT
    }

    for (const auto& entry : fileCountByMessage) {
        if (!message.empty()) {
            message += "\n";
        }
        message += std::to_string(entry.second) + " file(s) " + entry.first;
    }

    merged.isCompressed = anyCompressed;
    m_header = merged;
    m_files = readableFiles;
    m_pointFormats = std::move(pointFormats);
    m_currentFileIndex = 0;
    m_failuresInClosedFiles = 0;

    if (!OpenNextReadableFile()) {
        Close();
        return false;
    }

    m_isOpen = true;
    return true;
}

bool MergedPointCloudReader::OpenFileAtIndex(size_t index) {
    m_failuresInClosedFiles += m_currentReader.ReprojectionFailures();
    m_currentReader.Close();
    if (index >= m_files.size()) {
        return false;
    }
    if (!m_currentReader.Open(m_files[index])) {
        return false;
    }
    std::string ignoredMessage; // the same messages were reported when the set was opened
    return m_currentReader.SetReprojection(m_reprojection, ignoredMessage);
}

bool MergedPointCloudReader::OpenNextReadableFile() {
    while (m_currentFileIndex < m_files.size()) {
        if (OpenFileAtIndex(m_currentFileIndex)) {
            return true;
        }
        m_currentFileIndex++; // InputFileLog has the file that failed
    }
    return false;
}

void MergedPointCloudReader::Close() {
    m_currentReader.Close();
    m_files.clear();
    m_pointFormats.clear();
    m_currentFileIndex = 0;
    m_header = {};
    m_isOpen = false;
}

bool MergedPointCloudReader::IsOpen() const {
    return m_isOpen;
}

bool MergedPointCloudReader::ReadNextPoint(PointRecord& pt) {
    if (!m_isOpen) {
        return false;
    }

    while (!m_currentReader.ReadNextPoint(pt)) {
        m_currentFileIndex++;
        if (!OpenNextReadableFile()) {
            return false;
        }
    }

    return true;
}

uint64_t MergedPointCloudReader::ReprojectionFailures() const {
    return m_failuresInClosedFiles + m_currentReader.ReprojectionFailures();
}

void MergedPointCloudReader::Rewind() {
    if (!m_isOpen) {
        return;
    }
    m_currentReader.Close(); // starts the failure count of the next pass at zero
    m_failuresInClosedFiles = 0;
    m_currentFileIndex = 0;
    OpenNextReadableFile();
}

} // namespace fusion::lidar
