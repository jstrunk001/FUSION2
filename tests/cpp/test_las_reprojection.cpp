// Tests for reading a file's CRS from its header (WKT and GeoTIFF keys) and
// for LASReader / MergedPointCloudReader returning points in another CRS.
#include "fusion/cli/CrsOptions.h"
#include "fusion/crs/CoordTransform.h"
#include "fusion/crs/LasCrs.h"
#include "fusion/lidar/InputFileLog.h"
#include "fusion/lidar/LASPointCloud.h"
#include "fusion/lidar/MergedPointCloudReader.h"
#include "test_assert.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

using fusion::crs::CoordRef;
using fusion::crs::CoordTransform;
using fusion::lidar::LASHeaderInfo;
using fusion::lidar::LASReader;
using fusion::lidar::LASWriter;
using fusion::lidar::MergedPointCloudReader;
using fusion::lidar::PointRecord;
using fusion::lidar::Reprojection;

std::filesystem::path ScratchPath(const std::string& name) {
    return std::filesystem::temp_directory_path() / ("fusion_tests_reproj_" + name);
}

CoordRef MakeCrs(const std::string& text) {
    std::string error;
    CoordRef crs = CoordRef::FromText(text, error);
    if (!error.empty()) {
        std::cerr << "  could not read '" << text.substr(0, 40) << "': " << error << "\n";
    }
    return crs;
}

// Points on a regular pattern inside one UTM zone, heights from 0 to 60.
std::vector<PointRecord> MakePoints(size_t count, double baseX, double baseY) {
    std::vector<PointRecord> points(count);
    for (size_t point_i = 0; point_i < count; ++point_i) {
        points[point_i].x = baseX + 0.05 * static_cast<double>(point_i % 5000);
        points[point_i].y = baseY + 0.03 * static_cast<double>(point_i);
        points[point_i].z = 0.006 * static_cast<double>(point_i % 10000);
        points[point_i].intensity = static_cast<uint16_t>(point_i % 60000);
        points[point_i].returnNumber = 1;
        points[point_i].numberOfReturns = 1;
    }
    return points;
}

// Writes the points to a LAS 1.2 file (format 1), or LAS 1.4 (format 6), with the given CRS records.
bool WriteLas(const std::filesystem::path& path, const std::vector<PointRecord>& points,
              const std::string& wkt, const std::vector<LASHeaderInfo::RawVLR>& geoKeys, bool isLas14 = false) {
    LASHeaderInfo header;
    header.pointFormat = isLas14 ? 6 : 1;
    header.versionMajor = 1;
    header.versionMinor = isLas14 ? 4 : 2;
    header.xScaleFactor = header.yScaleFactor = header.zScaleFactor = 0.001;
    header.xOffset = std::floor(points.front().x);
    header.yOffset = std::floor(points.front().y);
    header.zOffset = 0.0;
    header.minX = header.minY = header.minZ = (std::numeric_limits<double>::max)();
    header.maxX = header.maxY = header.maxZ = std::numeric_limits<double>::lowest();
    for (const PointRecord& point : points) {
        header.minX = (std::min)(header.minX, point.x);
        header.maxX = (std::max)(header.maxX, point.x);
        header.minY = (std::min)(header.minY, point.y);
        header.maxY = (std::max)(header.maxY, point.y);
        header.minZ = (std::min)(header.minZ, point.z);
        header.maxZ = (std::max)(header.maxZ, point.z);
    }
    header.pointCount = points.size();
    header.projectionWKT = wkt;
    header.geoKeyVLRs = geoKeys;
    if (!wkt.empty()) {
        header.globalEncoding |= 0x0010;
    }
    LASWriter writer;
    if (!writer.Open(path, header)) {
        return false;
    }
    for (const PointRecord& point : points) {
        if (!writer.WritePoint(point)) {
            return false;
        }
    }
    writer.Close();
    return true;
}

// A GeoKeyDirectory record (ID 34735) with short-valued keys.
LASHeaderInfo::RawVLR MakeGeoKeys(const std::vector<std::pair<uint16_t, uint16_t>>& keys) {
    std::vector<uint16_t> words = { 1, 1, 0, static_cast<uint16_t>(keys.size()) };
    for (const auto& key : keys) {
        words.push_back(key.first);
        words.push_back(0);   // value stored in the entry itself
        words.push_back(1);
        words.push_back(key.second);
    }
    LASHeaderInfo::RawVLR record;
    record.recordID = 34735;
    record.description = "GeoKeyDirectoryTag";
    for (uint16_t word : words) {
        record.data.push_back(static_cast<uint8_t>(word & 0xFF));
        record.data.push_back(static_cast<uint8_t>(word >> 8));
    }
    return record;
}

// Adds extended records after the points of a LAS 1.4 file: one unrelated
// record, then the WKT. startShift moves the position the header gives for
// them, and lengthShift changes the length the WKT's record states.
void AppendExtendedWkt(const std::filesystem::path& path, const std::string& wkt, int64_t startShift, int64_t lengthShift) {
    uint64_t start = std::filesystem::file_size(path);
    auto makeRecord = [](const std::string& userID, uint16_t recordID, const std::string& data, int64_t shift) {
        std::string bytes(60, '\0');
        uint64_t length = data.size() + shift;
        std::memcpy(&bytes[2], userID.data(), userID.size());
        std::memcpy(&bytes[18], &recordID, sizeof(recordID));
        std::memcpy(&bytes[20], &length, sizeof(length));
        return bytes + data;
    };
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    file.seekp(0, std::ios::end);
    std::string records = makeRecord("other", 2112, "not a coordinate system", 0)
                          + makeRecord("LASF_Projection", 2112, wkt + '\0', lengthShift);
    file.write(records.data(), static_cast<std::streamsize>(records.size()));
    uint64_t statedStart = start + startShift;
    uint32_t count = 2;
    file.seekp(235);
    file.write(reinterpret_cast<const char*>(&statedStart), sizeof(statedStart));
    file.write(reinterpret_cast<const char*>(&count), sizeof(count));
}

bool Near(double a, double b, double tolerance) {
    return std::fabs(a - b) <= tolerance;
}

// largest difference between points read back and points converted directly
double LargestDifference(const std::vector<PointRecord>& read, const std::vector<PointRecord>& expected) {
    if (read.size() != expected.size()) {
        return (std::numeric_limits<double>::max)();
    }
    double largest = 0.0;
    for (size_t point_i = 0; point_i < read.size(); ++point_i) {
        largest = (std::max)(largest, std::fabs(read[point_i].x - expected[point_i].x));
        largest = (std::max)(largest, std::fabs(read[point_i].y - expected[point_i].y));
        largest = (std::max)(largest, std::fabs(read[point_i].z - expected[point_i].z));
    }
    return largest;
}

std::vector<PointRecord> ReadAll(LASReader& reader) {
    std::vector<PointRecord> points;
    PointRecord point;
    while (reader.ReadNextPoint(point)) {
        points.push_back(point);
    }
    return points;
}

} // namespace

int RunLasReprojectionTests() {
    std::cout << "LAS CRS reading and reprojection tests\n";
    int failures = 0;

    CoordRef utm10 = MakeCrs("EPSG:26910");
    CoordRef utm11 = MakeCrs("EPSG:26911");
    CoordRef geographic = MakeCrs("EPSG:4269");

    // 1. the CRS from a header with GeoTIFF keys: projected + vertical + unit
    {
        LASHeaderInfo header;
        header.geoKeyVLRs.push_back(MakeGeoKeys({ { 1024, 1 }, { 3072, 26910 }, { 4096, 5703 }, { 4099, 9003 } }));
        std::string problem;
        CoordRef crs = fusion::crs::CrsFromLasHeader(header, problem);
        CHECK(!crs.IsEmpty() && problem.empty(), failures);
        CHECK(crs.Codes() == "EPSG:26910+5703", failures);
        CHECK(crs.ZUnit().SameLengthAs({ "US survey foot", 1200.0 / 3937.0 }), failures);
    }

    // 2. GeoTIFF keys with a projected code only; the height unit follows the projection
    {
        LASHeaderInfo header;
        header.geoKeyVLRs.push_back(MakeGeoKeys({ { 1024, 1 }, { 3072, 2927 } }));
        // rasters made from the file get the system its keys name, in the
        // file's own WKT when it has one
        CHECK(MakeCrs(fusion::crs::OutputWktFromLasHeader(header)).Codes() == MakeCrs("EPSG:2927").Codes(), failures);
        LASHeaderInfo wktHeader = header;
        wktHeader.projectionWKT = MakeCrs("EPSG:26910").WKT();
        CHECK(fusion::crs::OutputWktFromLasHeader(wktHeader) == wktHeader.projectionWKT, failures);
        CHECK(fusion::crs::OutputWktFromLasHeader(LASHeaderInfo()).empty(), failures);
        std::string problem;
        CoordRef crs = fusion::crs::CrsFromLasHeader(header, problem);
        CHECK(!crs.IsEmpty(), failures);
        CHECK(crs.ZUnit().SameLengthAs({ "US survey foot", 1200.0 / 3937.0 }), failures);
    }

    // 3. keys that define a projection by parameters are reported, not guessed
    {
        LASHeaderInfo header;
        header.geoKeyVLRs.push_back(MakeGeoKeys({ { 1024, 1 }, { 3072, 32767 } }));
        std::string problem;
        CoordRef crs = fusion::crs::CrsFromLasHeader(header, problem);
        CHECK(crs.IsEmpty() && !problem.empty(), failures);
    }

    // 4. a header with no CRS records gives an empty CRS and no problem text
    {
        LASHeaderInfo header;
        std::string problem;
        CoordRef crs = fusion::crs::CrsFromLasHeader(header, problem);
        CHECK(crs.IsEmpty() && problem.empty(), failures);
    }

    // 5. a file with a WKT CRS: converted points equal the direct conversion,
    //    for more points than one block holds
    std::vector<PointRecord> sourcePoints = MakePoints(10000, 500000.0, 5000000.0);
    std::filesystem::path wktFile = ScratchPath("utm10_wkt.las");
    {
        CHECK(WriteLas(wktFile, sourcePoints, utm10.WKT(), {}), failures);

        LASReader plain;
        CHECK(plain.Open(wktFile), failures);
        std::vector<PointRecord> asStored = ReadAll(plain);
        CHECK(asStored.size() == sourcePoints.size(), failures);
        CHECK(Near(asStored[1234].x, sourcePoints[1234].x, 0.002), failures);

        std::string problem;
        CoordRef fromFile = fusion::crs::CrsFromLasFile(wktFile, problem);
        CHECK(fromFile.Codes() == "EPSG:26910", failures);

        // expected: the same stored points converted in one call
        std::vector<PointRecord> expected = asStored;
        const CoordTransform& direct = CoordTransform::Get(utm10, geographic);
        direct.Transform(&expected[0].x, &expected[0].y, &expected[0].z, expected.size(), sizeof(PointRecord));

        LASReader reader;
        CHECK(reader.Open(wktFile), failures);
        Reprojection spec;
        spec.target = geographic;
        std::string message;
        CHECK(reader.SetReprojection(spec, message), failures);
        CHECK(message.empty(), failures);
        CHECK(reader.IsReprojecting(), failures);
        std::vector<PointRecord> converted = ReadAll(reader);
        CHECK(converted.size() == 10000, failures);
        CHECK(LargestDifference(converted, expected) == 0.0, failures);
        CHECK(converted[100].intensity == asStored[100].intensity, failures);
        CHECK(reader.ReprojectionFailures() == 0, failures);

        // the header describes the converted file
        const LASHeaderInfo& header = reader.GetHeader();
        CHECK(header.isReprojected, failures);
        CHECK(header.minX < header.maxX && header.maxX < -122.0 && header.minX > -125.0, failures);
        CHECK(header.minY > 45.0 && header.maxY < 46.5, failures);
        CHECK(Near(header.nativeMinX, plain.GetHeader().minX, 1e-9), failures);
        CHECK(!header.projectionWKT.empty() && header.geoKeyVLRs.empty(), failures);
        CHECK((header.globalEncoding & 0x0010) != 0, failures);

        // rewinding reads the same converted points again
        reader.Rewind();
        std::vector<PointRecord> again = ReadAll(reader);
        CHECK(LargestDifference(again, expected) == 0.0, failures);

        // an extent query is in the converted coordinates
        double midX = converted[5000].x;
        double midY = converted[5000].y;
        size_t expectedInside = 0;
        for (const PointRecord& point : converted) {
            if (point.x >= midX - 0.0005 && point.x <= midX + 0.0005 && point.y >= midY - 0.002 && point.y <= midY + 0.002) {
                ++expectedInside;
            }
        }
        size_t foundInside = 0;
        reader.ReadPointsInExtent(midX - 0.0005, midY - 0.002, midX + 0.0005, midY + 0.002,
                                  [&](const PointRecord&) { ++foundInside; });
        CHECK(expectedInside > 0 && foundInside == expectedInside, failures);

        // asking for no target restores the file as stored
        Reprojection none;
        CHECK(reader.SetReprojection(none, message), failures);
        CHECK(!reader.IsReprojecting() && !reader.GetHeader().isReprojected, failures);
        std::vector<PointRecord> restored = ReadAll(reader);
        CHECK(LargestDifference(restored, asStored) == 0.0, failures);
    }

    // 6. a file with GeoTIFF keys instead of WKT is read the same way
    {
        std::filesystem::path keyFile = ScratchPath("utm10_keys.las");
        CHECK(WriteLas(keyFile, sourcePoints, "", { MakeGeoKeys({ { 1024, 1 }, { 3072, 26910 } }) }), failures);
        LASReader reader;
        CHECK(reader.Open(keyFile), failures);
        Reprojection spec;
        spec.target = utm11;
        std::string message;
        CHECK(reader.SetReprojection(spec, message) && message.empty() && reader.IsReprojecting(), failures);
        PointRecord first;
        CHECK(reader.ReadNextPoint(first), failures);
        // the same point, converted directly
        PointRecord expected = sourcePoints[0];
        CoordTransform::Get(utm10, utm11).Transform(&expected.x, &expected.y, &expected.z, 1, sizeof(PointRecord));
        CHECK(Near(first.x, expected.x, 0.002) && Near(first.y, expected.y, 0.002), failures);
    }

    // 7. a file with no CRS is read as already in the target, unless /incrs-style override is given
    {
        std::filesystem::path bareFile = ScratchPath("no_crs.las");
        CHECK(WriteLas(bareFile, sourcePoints, "", {}), failures);

        LASReader reader;
        CHECK(reader.Open(bareFile), failures);
        Reprojection spec;
        spec.target = geographic;
        std::string message;
        CHECK(reader.SetReprojection(spec, message), failures);
        CHECK(!message.empty(), failures);
        CHECK(!reader.IsReprojecting(), failures);
        PointRecord first;
        CHECK(reader.ReadNextPoint(first) && Near(first.x, sourcePoints[0].x, 0.002), failures);

        // with the file's CRS supplied, it is converted
        spec.sourceOverride = utm10;
        CHECK(reader.SetReprojection(spec, message) && message.empty() && reader.IsReprojecting(), failures);
        CHECK(reader.ReadNextPoint(first), failures);
        CHECK(first.x < -122.0 && first.x > -125.0, failures);
    }

    // 7b. WKT stored only in an extended record after the points (LAS 1.4)
    for (const std::string extension : { ".las", ".laz" }) {
        using fusion::lidar::InputFileLog;
        using fusion::lidar::InputFileStatus;
        InputFileLog::Instance().Clear();
        Reprojection spec;
        spec.target = utm11;
        std::string message;
        PointRecord first;

        // the record is found, and the points are converted
        std::filesystem::path wholeFile = ScratchPath("evlr" + extension);
        CHECK(WriteLas(wholeFile, sourcePoints, "", {}, true), failures);
        AppendExtendedWkt(wholeFile, utm10.WKT(), 0, 0);
        LASReader reader;
        CHECK(reader.Open(wholeFile), failures);
        CHECK(reader.GetHeader().projectionWKT == utm10.WKT(), failures);
        CHECK(reader.SetReprojection(spec, message) && message.empty() && reader.IsReprojecting(), failures);
        CHECK(ReadAll(reader).size() == sourcePoints.size(), failures);
        CHECK(!reader.GetReadSummary().isDamaged && InputFileLog::Instance().ProblemCount() == 0, failures);

        // records said to start outside the file, or longer than the file, or
        // at a wrapped-around position: named as damaged, every point still
        // read, and no conversion without /incrs
        struct BadRecord { std::string name; int64_t startShift; int64_t lengthShift; };
        const std::vector<BadRecord> badRecords = { { "past_end", 1000000000, 0 }, { "long", 0, 1000000000 },
                                                    { "huge_start", -static_cast<int64_t>(1) << 62, 0 },
                                                    { "huge_length", 0, -100000000 } };
        for (const BadRecord& bad : badRecords) {
            std::filesystem::path badFile = ScratchPath("evlr_" + bad.name + extension);
            CHECK(WriteLas(badFile, sourcePoints, "", {}, true), failures);
            AppendExtendedWkt(badFile, utm10.WKT(), bad.startShift, bad.lengthShift);
            LASReader badReader;
            CHECK(badReader.Open(badFile), failures);
            CHECK(badReader.GetHeader().projectionWKT.empty(), failures);
            CHECK(!badReader.GetHeader().projectionProblem.empty(), failures);
            CHECK(ReadAll(badReader).size() == sourcePoints.size(), failures);
            CHECK(badReader.GetReadSummary().isDamaged, failures);
            CHECK(!badReader.SetReprojection(spec, message) && message.find("/incrs") != std::string::npos, failures);
            Reprojection withSource = spec;
            withSource.sourceOverride = utm10;
            CHECK(badReader.SetReprojection(withSource, message) && badReader.IsReprojecting(), failures);
            CHECK(badReader.ReadNextPoint(first), failures);
        }
        CHECK(InputFileLog::Instance().ProblemCount() == badRecords.size(), failures);
        for (const auto& record : InputFileLog::Instance().Files()) {
            if (record.path != wholeFile) {
                CHECK(record.status == InputFileStatus::Damaged && record.pointsRead == sourcePoints.size(), failures);
            }
        }

        // a file that declares nothing is named with a note, and is not a problem
        InputFileLog::Instance().Clear();
        std::filesystem::path bareFile = ScratchPath("evlr_none" + extension);
        CHECK(WriteLas(bareFile, sourcePoints, "", {}, true), failures);
        LASReader bareReader;
        CHECK(bareReader.Open(bareFile) && bareReader.SetReprojection(spec, message), failures);
        CHECK(InputFileLog::Instance().Files().size() == 1 && !InputFileLog::Instance().Files()[0].note.empty(), failures);
        CHECK(InputFileLog::Instance().ProblemCount() == 0, failures);
        InputFileLog::Instance().Clear();
    }

    // 8. heights: converted by default, left alone with convertHeights = false
    {
        CoordRef utm10Feet = utm10;
        utm10Feet.SetZUnit({ "foot", 0.3048 });
        std::filesystem::path feetFile = ScratchPath("heights_feet.las");
        CHECK(WriteLas(feetFile, sourcePoints, utm10Feet.WKT(), {}), failures);

        // the WKT does not carry the height unit of a projected-only CRS; the
        // override does
        LASReader reader;
        CHECK(reader.Open(feetFile), failures);
        Reprojection spec;
        spec.target = utm10;                 // meters
        spec.sourceOverride = utm10Feet;     // heights in feet
        std::string message;
        CHECK(reader.SetReprojection(spec, message), failures);
        PointRecord first;
        PointRecord tenth;
        CHECK(reader.ReadNextPoint(first), failures);
        for (int skip_i = 0; skip_i < 9; ++skip_i) {
            CHECK(reader.ReadNextPoint(tenth), failures);
        }
        // the tenth point has a stored height of 0.054; the first has 0
        CHECK(Near(tenth.z, 0.054 * 0.3048, 0.0005), failures);
        CHECK(Near(tenth.x, sourcePoints[9].x, 0.002), failures);  // same projection: x unchanged

        spec.convertHeights = false;
        CHECK(reader.SetReprojection(spec, message), failures);
        CHECK(reader.ReadNextPoint(first), failures);
        for (int skip_i = 0; skip_i < 9; ++skip_i) {
            CHECK(reader.ReadNextPoint(tenth), failures);
        }
        CHECK(Near(tenth.z, 0.054, 0.0005), failures);
    }

    // 9. several files in different CRSs, read as one in the first one's CRS
    {
        std::vector<PointRecord> zone11Points = MakePoints(300, 300000.0, 5000000.0);
        std::filesystem::path firstFile = ScratchPath("merge_utm10.las");
        std::filesystem::path secondFile = ScratchPath("merge_utm11.las");
        CHECK(WriteLas(firstFile, MakePoints(500, 500000.0, 5000000.0), utm10.WKT(), {}), failures);
        CHECK(WriteLas(secondFile, zone11Points, utm11.WKT(), {}), failures);

        MergedPointCloudReader merged;
        Reprojection spec;
        spec.target = utm10;
        std::string message;
        CHECK(merged.Open({ firstFile, secondFile }, spec, message), failures);
        CHECK(message.empty(), failures);
        CHECK(merged.GetPointCount() == 800, failures);
        const LASHeaderInfo& header = merged.GetHeader();
        CHECK(header.isReprojected, failures);

        // zone 11's x = 300000 is far east of zone 10's x = 500000 band
        std::vector<PointRecord> all;
        PointRecord point;
        while (merged.ReadNextPoint(point)) {
            all.push_back(point);
        }
        CHECK(all.size() == 800, failures);
        PointRecord expected = zone11Points[0];
        CoordTransform::Get(utm11, utm10).Transform(&expected.x, &expected.y, &expected.z, 1, sizeof(PointRecord));
        CHECK(Near(all[500].x, expected.x, 0.002) && Near(all[500].y, expected.y, 0.002), failures);
        CHECK(all[500].x != zone11Points[0].x, failures);
        CHECK(header.minX <= all[0].x && header.maxX >= all[500].x, failures);
        CHECK(merged.ReprojectionFailures() == 0, failures);

        // and without a target, the files are read as stored
        MergedPointCloudReader plain;
        CHECK(plain.Open({ firstFile, secondFile }), failures);
        CHECK(!plain.GetHeader().isReprojected, failures);
    }

    // 10. the command line options
    {
        fusion::cli::ArgumentParser parser("test", "test");
        fusion::cli::CrsOptions::RegisterOptions(parser);
        const char* arguments[] = { "test", "/outcrs:EPSG:32610", "/incrs", "EPSG:26910", "/noautoz" };
        CHECK(parser.Parse(5, const_cast<char**>(arguments)), failures);
        fusion::cli::CrsOptions options;
        std::string error;
        CHECK(fusion::cli::CrsOptions::FromParser(parser, options, error), failures);
        CHECK(options.HasOutCrs() && options.outCrs.Codes() == "EPSG:32610", failures);
        CHECK(options.inCrs.Codes() == "EPSG:26910", failures);
        CHECK(!options.convertHeights, failures);
        CHECK(options.ToReprojection().IsActive(), failures);

        // a LAS file as the source of a CRS
        std::string wktPath = wktFile.string();
        fusion::cli::ArgumentParser fromFileParser("test", "test");
        fusion::cli::CrsOptions::RegisterOptions(fromFileParser);
        std::string outArgument = "/outcrs:" + wktPath;
        const char* fileArguments[] = { "test", outArgument.c_str() };
        CHECK(fromFileParser.Parse(2, const_cast<char**>(fileArguments)), failures);
        CHECK(fusion::cli::CrsOptions::FromParser(fromFileParser, options, error), failures);
        CHECK(options.outCrs.Codes() == "EPSG:26910", failures);

        // nothing given: nothing active
        fusion::cli::ArgumentParser emptyParser("test", "test");
        fusion::cli::CrsOptions::RegisterOptions(emptyParser);
        const char* noArguments[] = { "test" };
        CHECK(emptyParser.Parse(1, const_cast<char**>(noArguments)), failures);
        CHECK(fusion::cli::CrsOptions::FromParser(emptyParser, options, error), failures);
        CHECK(!options.HasOutCrs() && !options.ToReprojection().IsActive() && options.convertHeights, failures);

        // an unreadable CRS is an error that names the option
        fusion::cli::ArgumentParser badParser("test", "test");
        fusion::cli::CrsOptions::RegisterOptions(badParser);
        const char* badArguments[] = { "test", "/outcrs:EPSG:999999999" };
        CHECK(badParser.Parse(2, const_cast<char**>(badArguments)), failures);
        CHECK(!fusion::cli::CrsOptions::FromParser(badParser, options, error), failures);
        CHECK(error.find("outcrs") != std::string::npos, failures);
    }

    if (failures == 0) {
        std::cout << "  all LAS CRS tests passed\n";
    }
    return failures;
}
