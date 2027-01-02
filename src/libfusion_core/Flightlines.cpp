// Adapted from Lazuli's FlightlineHandler (lazuli/src/run), which derives from
// Lapis (https://github.com/jontkane/Lapis), BSD 3-clause license, copyright
// University of Washington; the full notice is in lazuli/LICENSE.txt and NOTICE.md.
#include "fusion/acquisition/Flightlines.h"

#include "fusion/acquisition/PointFileRun.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <tuple>

namespace fusion::acquisition {

namespace {

// Kept returns held per line in one file before they are reduced to a hull.
constexpr size_t kOutlineBuffer = 65536;

// Drops every second timed sample.
void HalveSamples(FlightlineCollector::Line& line) {
    size_t numKept = 0;
    for (size_t sample_i = 0; sample_i < line.timed.size(); sample_i += 2) {
        line.timed[numKept++] = line.timed[sample_i];
    }
    line.timed.resize(numKept);
    line.stride *= 2;
}

// The values of a moving window, held so the k-th smallest is found quickly.
// Every value is known beforehand; its place in sorted order is its slot, and
// a tree of counts over the slots answers "which slot is the k-th in use".
class SortedWindow {
public:
    explicit SortedWindow(const std::vector<double>& values)
        : m_sorted(values.size()), m_slot(values.size()), m_counts(values.size() + 1, 0) {
        std::vector<size_t> order(values.size());
        std::iota(order.begin(), order.end(), size_t(0));
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return values[a] < values[b] || (values[a] == values[b] && a < b);
        });
        for (size_t slot_i = 0; slot_i < order.size(); ++slot_i) {
            m_slot[order[slot_i]] = slot_i;
            m_sorted[slot_i] = values[order[slot_i]];
        }
        while (m_topStep * 2 <= values.size()) {
            m_topStep *= 2;
        }
    }

    void Add(size_t valueIndex) { Change(valueIndex, 1); }
    void Remove(size_t valueIndex) { Change(valueIndex, -1); }

    // rank 0 is the smallest value in the window
    double ValueAtRank(size_t rank) const {
        int64_t remaining = static_cast<int64_t>(rank) + 1;
        size_t position = 0;
        for (size_t step = m_topStep; step > 0; step /= 2) {
            if (position + step < m_counts.size() && m_counts[position + step] < remaining) {
                position += step;
                remaining -= m_counts[position];
            }
        }
        return m_sorted[position];
    }

private:
    void Change(size_t valueIndex, int64_t amount) {
        // each step adds the lowest set bit, which walks up the tree
        for (size_t node = m_slot[valueIndex] + 1; node < m_counts.size(); node += node & (~node + 1)) {
            m_counts[node] += amount;
        }
    }

    std::vector<double> m_sorted;
    std::vector<size_t> m_slot;
    std::vector<int64_t> m_counts;
    size_t m_topStep{1};
};

fusion::vector::VertexList ToVertices(const std::vector<LineSample>& samples) {
    fusion::vector::VertexList vertices;
    vertices.reserve(samples.size());
    for (const LineSample& sample : samples) {
        vertices.push_back({sample.x, sample.y});
    }
    return vertices;
}

Flightline BuildFlightline(uint16_t sourceId, FlightlineCollector::Line& line, double metersPerUnit) {
    Flightline result;
    result.sourceId = sourceId;
    result.numPoints = line.numPoints;
    result.hasGpsTime = line.startTime <= line.endTime;
    if (result.hasGpsTime) {
        result.startTime = line.startTime;
        result.endTime = line.endTime;
    }

    // 1. the outline of the kept returns (the first return of a line is always kept)
    std::vector<LineSample> hull = ConvexHull(std::move(line.outline));
    double area = RingArea(hull);
    if (area > 0.0) {
        result.outline = ToVertices(hull);
        result.areaSquareMeters = area * metersPerUnit * metersPerUnit;
    }else{
        // one return, or returns on a straight line, enclose no area; a box
        // half a meter around them keeps the feature visible on a map
        double margin = 0.5 / metersPerUnit;
        double minX = hull.front().x, maxX = hull.front().x, minY = hull.front().y, maxY = hull.front().y;
        for (const LineSample& corner : hull) {
            minX = (std::min)(minX, corner.x);
            maxX = (std::max)(maxX, corner.x);
            minY = (std::min)(minY, corner.y);
            maxY = (std::max)(maxY, corner.y);
        }
        result.outline = {{minX - margin, minY - margin}, {maxX + margin, minY - margin}, {maxX + margin, maxY + margin},
                          {minX - margin, maxY + margin}, {minX - margin, minY - margin}};
    }

    // 2. the center line: sort by time, split on time gaps, smooth each
    //    continuous segment independently, split on implausible spatial jumps
    //    between smoothed samples, and thin each surviving part
    if (!line.timed.empty()) {
        std::sort(line.timed.begin(), line.timed.end(), [](const LineSample& a, const LineSample& b) {
            return std::tie(a.time, a.x, a.y) < std::tie(b.time, b.x, b.y);
        });
        const double maxTimeGap = FlightlineCollector::kMaxTimeGapSeconds;
        const double maxSpatialGap = FlightlineCollector::kMaxSpatialGapMeters / metersPerUnit;
        const double vertexSpacing = FlightlineCollector::kVertexSpacingMeters / metersPerUnit;

        size_t segStart = 0;
        while (segStart < line.timed.size()) {
            size_t segEnd = segStart + 1;
            while (segEnd < line.timed.size() &&
                   line.timed[segEnd].time - line.timed[segEnd - 1].time <= maxTimeGap) {
                ++segEnd;
            }
            if (segEnd - segStart >= 2) {
                std::vector<LineSample> rawSegment(line.timed.begin() + static_cast<ptrdiff_t>(segStart),
                                                   line.timed.begin() + static_cast<ptrdiff_t>(segEnd));
                std::vector<LineSample> smoothed = MovingMedian(rawSegment, 0.5 * FlightlineCollector::kSmoothingWindowSeconds);

                // Split smoothed samples on large spatial jumps so disjoint
                // passes with close timestamps never bridge empty space.
                size_t partStart = 0;
                while (partStart < smoothed.size()) {
                    size_t partEnd = partStart + 1;
                    while (partEnd < smoothed.size()) {
                        double dist = std::hypot(smoothed[partEnd].x - smoothed[partEnd - 1].x,
                                                 smoothed[partEnd].y - smoothed[partEnd - 1].y);
                        if (dist > maxSpatialGap) break;
                        ++partEnd;
                    }
                    if (partEnd - partStart >= 2) {
                        std::vector<LineSample> part(smoothed.begin() + static_cast<ptrdiff_t>(partStart),
                                                     smoothed.begin() + static_cast<ptrdiff_t>(partEnd));
                        std::vector<LineSample> thinned = ThinByDistance(part, vertexSpacing);
                        if (thinned.size() >= 2) {
                            for (size_t vertex_i = 1; vertex_i < thinned.size(); ++vertex_i) {
                                result.lengthMeters += std::hypot(thinned[vertex_i].x - thinned[vertex_i - 1].x,
                                                                  thinned[vertex_i].y - thinned[vertex_i - 1].y) * metersPerUnit;
                            }
                            result.centerlines.push_back(ToVertices(thinned));
                        }
                    }
                    partStart = partEnd;
                }
            }
            segStart = segEnd;
        }
        line.timed = std::vector<LineSample>();
    }
    return result;
}

} // namespace

FlightlineCollector::FlightlineCollector(size_t maxSamplesPerLine) : m_maxSamples((std::max)(maxSamplesPerLine, size_t(2))) {}

void FlightlineCollector::AddPoint(FileLines& lines, const fusion::lidar::PointRecord& point) const {
    // 1. later returns of a pulse say nothing more about where the aircraft flew
    if (point.returnNumber != 1) {
        return;
    }
    Line& line = lines[point.pointSourceID];
    bool isKept = line.numPoints % kKeepEvery == 0;
    line.numPoints++;

    // 2. a GPS time of 0 means the file carries none (point formats 0 and 2)
    bool hasTime = point.gpsTime != 0.0;
    if (hasTime) {
        line.startTime = (std::min)(line.startTime, point.gpsTime);
        line.endTime = (std::max)(line.endTime, point.gpsTime);
    }
    if (!isKept) {
        return;
    }

    // 3. keep the return for the outline and, with a time, for the center line
    line.outline.push_back({point.x, point.y, point.gpsTime});
    if (line.outline.size() >= kOutlineBuffer) {
        line.outline = ConvexHull(std::move(line.outline));
    }
    if (hasTime) {
        if (line.numTimed % line.stride == 0) {
            line.timed.push_back({point.x, point.y, point.gpsTime});
            if (line.timed.size() > m_maxSamples) {
                HalveSamples(line);
            }
        }
        line.numTimed++;
    }
}

void FlightlineCollector::Merge(FileLines&& lines) {
    for (auto& [sourceId, part] : lines) {
        Line& total = m_lines[sourceId];
        total.numPoints += part.numPoints;
        total.startTime = (std::min)(total.startTime, part.startTime);
        total.endTime = (std::max)(total.endTime, part.endTime);
        total.outline.insert(total.outline.end(), part.outline.begin(), part.outline.end());
        total.outline = ConvexHull(std::move(total.outline));

        // both parts must be thinned alike before they are joined
        while (part.stride < total.stride) {
            HalveSamples(part);
        }
        while (total.stride < part.stride) {
            HalveSamples(total);
        }
        total.timed.insert(total.timed.end(), part.timed.begin(), part.timed.end());
        while (total.timed.size() > m_maxSamples) {
            HalveSamples(total);
        }
    }
}

std::vector<Flightline> FlightlineCollector::Finish(double metersPerUnit, int numThreads) {
    std::vector<std::pair<uint16_t, Line*>> order;
    for (auto& entry : m_lines) {
        order.emplace_back(entry.first, &entry.second);
    }
    std::vector<Flightline> result(order.size());
    RunInOrder<char>(order.size(), numThreads, [&](size_t line_i) {
        result[line_i] = BuildFlightline(order[line_i].first, *order[line_i].second, metersPerUnit);
        return char(0);
    }, [](size_t, char) {});
    m_lines.clear();
    return result;
}

std::vector<LineSample> ConvexHull(std::vector<LineSample> samples) {
    if (samples.size() < 3) {
        return samples;
    }
    std::sort(samples.begin(), samples.end(), [](const LineSample& a, const LineSample& b) {
        return a.x < b.x || (a.x == b.x && a.y < b.y);
    });
    auto turn = [](const LineSample& origin, const LineSample& a, const LineSample& b) {
        return (a.x - origin.x) * (b.y - origin.y) - (a.y - origin.y) * (b.x - origin.x);
    };
    std::vector<LineSample> hull;

    // 1. lower side, left to right
    for (const LineSample& sample : samples) {
        while (hull.size() >= 2 && turn(hull[hull.size() - 2], hull.back(), sample) <= 0.0) {
            hull.pop_back();
        }
        hull.push_back(sample);
    }

    // 2. upper side, right to left, ending on the first corner again
    const size_t lowerSize = hull.size() + 1;
    for (auto sample = samples.rbegin(); sample != samples.rend(); ++sample) {
        while (hull.size() >= lowerSize && turn(hull[hull.size() - 2], hull.back(), *sample) <= 0.0) {
            hull.pop_back();
        }
        hull.push_back(*sample);
    }
    return hull;
}

double RingArea(const std::vector<LineSample>& ring) {
    if (ring.size() < 4) {
        return 0.0;
    }
    // measured from the first corner, so large coordinates lose no precision
    const double originX = ring.front().x;
    const double originY = ring.front().y;
    double twiceArea = 0.0;
    for (size_t corner_i = 0; corner_i + 1 < ring.size(); ++corner_i) {
        const LineSample& a = ring[corner_i];
        const LineSample& b = ring[corner_i + 1];
        twiceArea += (a.x - originX) * (b.y - originY) - (b.x - originX) * (a.y - originY);
    }
    return std::abs(twiceArea) * 0.5;
}

std::vector<LineSample> MovingMedian(const std::vector<LineSample>& samples, double halfWindow) {
    std::vector<double> xValues;
    std::vector<double> yValues;
    for (const LineSample& sample : samples) {
        xValues.push_back(sample.x);
        yValues.push_back(sample.y);
    }
    SortedWindow xWindow(xValues);
    SortedWindow yWindow(yValues);

    std::vector<LineSample> smoothed;
    smoothed.reserve(samples.size());
    size_t first = 0;   // first sample in the window
    size_t end = 0;     // one past the last
    for (const LineSample& sample : samples) {
        while (end < samples.size() && samples[end].time <= sample.time + halfWindow) {
            xWindow.Add(end);
            yWindow.Add(end);
            ++end;
        }
        while (samples[first].time < sample.time - halfWindow) {
            xWindow.Remove(first);
            yWindow.Remove(first);
            ++first;
        }
        size_t middle = (end - first) / 2;
        smoothed.push_back({xWindow.ValueAtRank(middle), yWindow.ValueAtRank(middle), sample.time});
    }
    return smoothed;
}

std::vector<LineSample> ThinByDistance(const std::vector<LineSample>& samples, double step) {
    std::vector<LineSample> kept;
    if (samples.empty()) {
        return kept;
    }
    kept.push_back(samples.front());
    double traveled = 0.0;
    for (size_t sample_i = 1; sample_i < samples.size(); ++sample_i) {
        traveled += std::hypot(samples[sample_i].x - samples[sample_i - 1].x, samples[sample_i].y - samples[sample_i - 1].y);
        if (traveled >= step) {
            kept.push_back(samples[sample_i]);
            traveled = 0.0;
        }
    }
    if (kept.size() < 2 || kept.back().x != samples.back().x || kept.back().y != samples.back().y) {
        kept.push_back(samples.back());
    }
    return kept;
}

bool WriteFlightlines(const std::filesystem::path& path, const std::vector<Flightline>& lines,
                      const std::string& projectionWKT, std::string& error) {
    using namespace fusion::vector;
    GeoPackageWriter writer;
    if (!writer.Open(path, error)) {
        return false;
    }
    const std::vector<FieldDef> fields = {
        {"source_id", FieldType::Integer}, {"n_points", FieldType::Integer64},
        {"gps_time_start", FieldType::Real}, {"gps_time_end", FieldType::Real},
        {"centerline_length_m", FieldType::Real}, {"hull_area_m2", FieldType::Real}};
    int centerLayer = writer.AddLayer("centerlines", GeometryType::MultiLineString, fields, projectionWKT, error);
    if (centerLayer < 0) {
        return false;
    }
    int extentLayer = writer.AddLayer("extents", GeometryType::Polygon, fields, projectionWKT, error);
    if (extentLayer < 0) {
        return false;
    }

    // a flightline without GPS time still gets a row in "centerlines", with no
    // geometry, so the two layers match row for row
    for (const Flightline& line : lines) {
        std::vector<FieldValue> values = {line.sourceId, static_cast<int64_t>(line.numPoints), line.startTime, line.endTime,
                                          line.lengthMeters, line.areaSquareMeters};
        writer.AddMultiLine(centerLayer, line.centerlines, values);
        writer.AddPolygon(extentLayer, {line.outline, {}}, values);
    }
    return writer.Close(error);   // reports any feature that failed
}

} // namespace fusion::acquisition
