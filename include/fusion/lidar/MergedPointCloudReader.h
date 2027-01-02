#ifndef FUSION_LIDAR_MERGEDPOINTCLOUDREADER_H
#define FUSION_LIDAR_MERGEDPOINTCLOUDREADER_H

#include "fusion/lidar/LASPointCloud.h"

#include <filesystem>
#include <vector>

namespace fusion::lidar {

// Streams points from several LAS/LAZ files in sequence as though they were
// one file -- the same public surface as LASReader (Open/Close/IsOpen/
// GetHeader/GetPointCount/ReadNextPoint/Rewind), so any tool's existing
// `while (reader.ReadNextPoint(pt))` loop works unchanged against either
// type. Only one underlying file is open at a time (opened lazily as each
// prior file is exhausted), matching LASReader's own streaming design --
// point count/extent do not depend on holding every file open at once.
// A file that cannot be opened is skipped and named by InputFileLog; Open
// fails only when no file can be opened.
class MergedPointCloudReader {
public:
    MergedPointCloudReader();
    ~MergedPointCloudReader();

    MergedPointCloudReader(const MergedPointCloudReader&) = delete;
    MergedPointCloudReader& operator=(const MergedPointCloudReader&) = delete;
    MergedPointCloudReader(MergedPointCloudReader&&) noexcept;
    MergedPointCloudReader& operator=(MergedPointCloudReader&&) noexcept;

    bool Open(const std::vector<std::filesystem::path>& files);

    // Same, with every file read in spec.target coordinates (see
    // LASReader::SetReprojection). The header's extent is then the union of
    // the files' converted extents, and its CRS is the target. message gets
    // one line for each kind of problem found, with the number of files
    // affected (for example files that declare no CRS and are read as
    // already in the target CRS). Returns false, with message naming the
    // file, when a file cannot be converted.
    bool Open(const std::vector<std::filesystem::path>& files, const Reprojection& spec, std::string& message);
    void Close();
    bool IsOpen() const;

    const LASHeaderInfo& GetHeader() const { return m_header; }
    uint64_t GetPointCount() const { return m_header.pointCount; }

    // Point format of every readable input file, in read order, and the
    // point format of the file that returned the most recent point.
    const std::vector<uint8_t>& GetPointFormats() const { return m_pointFormats; }
    uint8_t GetCurrentPointFormat() const { return m_currentReader.GetHeader().pointFormat; }

    bool ReadNextPoint(PointRecord& pt);
    void Rewind();

    // Points left out because PROJ could not convert them, over all files
    // read so far.
    uint64_t ReprojectionFailures() const;

private:
    bool OpenFileAtIndex(size_t index);

    // Opens the file at m_currentFileIndex, or the next one after it that
    // can be opened. Returns false when none is left.
    bool OpenNextReadableFile();

    std::vector<std::filesystem::path> m_files;
    std::vector<uint8_t> m_pointFormats;
    size_t m_currentFileIndex{0};
    LASReader m_currentReader;
    LASHeaderInfo m_header;
    bool m_isOpen{false};
    Reprojection m_reprojection;
    uint64_t m_failuresInClosedFiles{0};
};

} // namespace fusion::lidar

#endif // FUSION_LIDAR_MERGEDPOINTCLOUDREADER_H
