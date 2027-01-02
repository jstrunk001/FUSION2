// Adapted from Lazuli's FlightlineHandler (lazuli/src/run), which derives from
// Lapis (https://github.com/jontkane/Lapis), BSD 3-clause license, copyright
// University of Washington; the full notice is in lazuli/LICENSE.txt and NOTICE.md.
#ifndef FUSION_ACQUISITION_FLIGHTLINES_H
#define FUSION_ACQUISITION_FLIGHTLINES_H

#include "fusion/lidar/LASPointCloud.h"
#include "fusion/vector/GeoPackageWriter.h"

#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace fusion::acquisition {

// A first return kept to draw a flightline.
struct LineSample {
    double x{0.0};
    double y{0.0};
    double time{0.0};   // GPS time, seconds
};

// One flightline (one point source ID), ready to write.
struct Flightline {
    int64_t sourceId{0};
    uint64_t numPoints{0};                 // first returns
    bool hasGpsTime{false};
    double startTime{0.0};
    double endTime{0.0};
    // Separate continuous line parts (empty without GPS time, or when every
    // timed sample is isolated past the gap limits).
    std::vector<fusion::vector::VertexList> centerlines;
    double lengthMeters{0.0};
    fusion::vector::VertexList outline;    // closed ring around the kept returns
    double areaSquareMeters{0.0};
};

// Collects one first return in 100 per source ID and turns them into a center
// line and an outline per flightline.
class FlightlineCollector {
public:
    static constexpr uint64_t kKeepEvery = 100;             // one first return in this many is kept
    static constexpr double kSmoothingWindowSeconds = 0.5;  // width of the moving median
    static constexpr double kMaxTimeGapSeconds = kSmoothingWindowSeconds; // breaks a centerline on sparse time gaps
    static constexpr double kMaxSpatialGapMeters = 500.0;   // breaks a smoothed centerline on implausible jumps
    static constexpr double kVertexSpacingMeters = 100.0;   // distance between center line vertices

    struct Line {
        uint64_t numPoints{0};
        double startTime{std::numeric_limits<double>::max()};
        double endTime{std::numeric_limits<double>::lowest()};
        std::vector<LineSample> timed;     // kept returns with a GPS time, for the center line
        std::vector<LineSample> outline;   // kept returns, reduced now and then to the corners of their hull
        uint64_t stride{1};                // timed holds one in this many of the kept returns
        uint64_t numTimed{0};              // kept returns with a GPS time seen so far
    };
    using FileLines = std::map<uint16_t, Line>;

    // maxSamplesPerLine limits memory: a flightline with more samples than
    // this drops every second one, as often as needed.
    explicit FlightlineCollector(size_t maxSamplesPerLine = 1000000);

    void AddPoint(FileLines& lines, const fusion::lidar::PointRecord& point) const;

    // Files must be merged in a fixed order for a repeatable result.
    void Merge(FileLines&& lines);

    // The flightlines in order of source ID. metersPerUnit is the length of a
    // coordinate unit in meters.
    std::vector<Flightline> Finish(double metersPerUnit, int numThreads);

private:
    size_t m_maxSamples;
    FileLines m_lines;
};

// The steps of Finish, separate so they can be tested.

// The corners of the smallest convex shape around the samples, counter-clockwise,
// with the first corner repeated at the end (Andrew's monotone chain).
std::vector<LineSample> ConvexHull(std::vector<LineSample> samples);

// Area of a closed ring, in squared coordinate units.
double RingArea(const std::vector<LineSample>& ring);

// Replaces x and y of each sample by their medians (separately) over the
// samples within halfWindow seconds of it. Samples must be sorted by time.
std::vector<LineSample> MovingMedian(const std::vector<LineSample>& samples, double halfWindow);

// Keeps the first sample, one sample per step of distance along the line, and the last.
std::vector<LineSample> ThinByDistance(const std::vector<LineSample>& samples, double step);

// Writes the layers "centerlines" and "extents", one feature per flightline in
// each, with the fields source_id, n_points, gps_time_start, gps_time_end,
// centerline_length_m, and hull_area_m2.
bool WriteFlightlines(const std::filesystem::path& path, const std::vector<Flightline>& lines,
                      const std::string& projectionWKT, std::string& error);

} // namespace fusion::acquisition

#endif // FUSION_ACQUISITION_FLIGHTLINES_H
