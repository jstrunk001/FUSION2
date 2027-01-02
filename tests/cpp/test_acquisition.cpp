// Tests for the acquisition products: length options, grids, ordered parallel
// work, the quality report, the intensity image, and flightline geometry.
#include "fusion/acquisition/Flightlines.h"
#include "fusion/acquisition/IntensityImage.h"
#include "fusion/acquisition/OutputGrid.h"
#include "fusion/acquisition/PointFileRun.h"
#include "fusion/acquisition/QualityReport.h"
#include "fusion/cli/LengthOption.h"
#include "test_assert.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace fusion::acquisition;
using fusion::cli::LengthOption;
using fusion::lidar::PointRecord;

constexpr double kSurveyFoot = 1200.0 / 3937.0;

PointRecord MakePoint(double x, double y, int returnNumber, int classification, int sourceId, double time = 0.0, int intensity = 0) {
    PointRecord point;
    point.x = x;
    point.y = y;
    point.returnNumber = static_cast<uint8_t>(returnNumber);
    point.classification = static_cast<uint8_t>(classification);
    point.pointSourceID = static_cast<uint16_t>(sourceId);
    point.gpsTime = time;
    point.intensity = static_cast<uint16_t>(intensity);
    return point;
}

int TestLengthOption() {
    int failures = 0;
    std::string error;
    LengthOption length;
    CHECK(LengthOption::Parse("cellsize", "10m", length, error), failures);
    CHECK(length.InCrsUnits(1.0) == 10.0, failures);
    CHECK(std::abs(length.InCrsUnits(kSurveyFoot) - 32.80833333333333) < 1e-9, failures);
    CHECK(length.Label(kSurveyFoot) == "10m", failures);
    CHECK(LengthOption::Parse("cellsize", "6 ft", length, error), failures);
    CHECK(std::abs(length.InCrsUnits(1.0) - 1.8288) < 1e-12, failures);
    // a plain number is in the CRS's units, whatever they are
    CHECK(LengthOption::Parse("cellsize", "2.5", length, error), failures);
    CHECK(length.InCrsUnits(0.3048) == 2.5, failures);
    CHECK(length.Label(0.3048) == "2.5ft", failures);
    CHECK(length.Label(1.0) == "2.5m", failures);
    for (const char* text : {"", "0", "-1m", "m", "5km", "nan"}) {
        CHECK(!LengthOption::Parse("cellsize", text, length, error), failures);
    }
    return failures;
}

int TestGrid() {
    int failures = 0;

    // 1. cell edges on multiples of the cell size, as gridmetrics lays them out
    OutputGrid grid = OutputGrid::ForExtent({103.0, 207.0, 125.0, 231.0}, 10.0, false);
    CHECK(grid.minX == 100.0 && grid.maxY == 240.0 && grid.cols == 3 && grid.rows == 4, failures);
    OutputGrid fixedGrid = OutputGrid::ForExtent({103.0, 207.0, 123.0, 227.0}, 10.0, true);
    CHECK(fixedGrid.minX == 103.0 && fixedGrid.maxY == 227.0 && fixedGrid.cols == 2 && fixedGrid.rows == 2, failures);

    // 2. points on inner edges go right and down, points on the outer edge stay in
    int64_t col = -1, row = -1;
    CHECK(grid.FindCell(110.0, 230.0, col, row) && col == 1 && row == 1, failures);
    CHECK(grid.FindCell(130.0, 200.0, col, row) && col == 2 && row == 3, failures);
    CHECK(!grid.FindCell(131.0, 220.0, col, row), failures);
    CHECK(!grid.FindCell(99.0, 220.0, col, row), failures);

    // 3. one column of points on a cell edge still gets a cell
    OutputGrid line = OutputGrid::ForExtent({100.0, 200.0, 100.0, 200.0}, 10.0, false);
    CHECK(line.cols == 1 && line.rows == 1 && line.FindCell(100.0, 200.0, col, row), failures);

    // 4. memory and size limits
    std::string error;
    OutputGrid wide = OutputGrid::ForExtent({0.0, 0.0, 100000.0, 100000.0}, 1.0, false);
    CHECK(!CheckGridMemory(wide, 16.0, 32.0, error), failures);
    CHECK(CheckGridMemory(wide, 16.0, 0.0, error), failures);
    return failures;
}

int TestRunInOrder() {
    int failures = 0;
    for (int numThreads : {1, 6}) {
        std::vector<size_t> merged;
        RunInOrder<size_t>(200, numThreads, [](size_t item) { return item * item; },
                           [&](size_t item, size_t&& result) {
                               if (result == item * item) merged.push_back(item);
                           });
        CHECK(merged.size() == 200 && std::is_sorted(merged.begin(), merged.end()), failures);

        // a failure stops the run and reaches the caller, from the work and from the merging
        for (bool failInWork : {true, false}) {
            bool isCaught = false;
            try {
                RunInOrder<int>(100, numThreads,
                                [&](size_t item) { if (failInWork && item == 40) throw std::runtime_error("work"); return 0; },
                                [&](size_t item, int&&) { if (!failInWork && item == 40) throw std::runtime_error("merge"); });
            } catch (const std::runtime_error&) {
                isCaught = true;
            }
            CHECK(isCaught, failures);
        }
    }
    RunInOrder<int>(0, 4, [](size_t) { return 0; }, [](size_t, int&&) {});
    return failures;
}

int TestQualityReport() {
    int failures = 0;

    // 5 x 5 cells of 10 units, 4 pulses in every cell but the center-right one,
    // which has 1; two files split the area between columns 2 and 3
    const OutputGrid pulseGrid = OutputGrid::ForExtent({0.0, 0.0, 50.0, 50.0}, 10.0, false);
    const OutputGrid groundGrid = OutputGrid::ForExtent({0.0, 0.0, 50.0, 50.0}, 5.0, false);
    const std::vector<InputFile> files = {{"a", {0.0, 0.0, 29.0, 50.0}, 1}, {"b", {30.0, 0.0, 50.0, 50.0}, 1}};
    for (bool isReversed : {false, true}) {
        QualityReport report(pulseGrid, groundGrid, true);
        CHECK(report.IsEmpty(), failures);
        std::vector<QualityReport::FileCounts> parts;
        for (const InputFile& file : files) {
            parts.push_back(report.StartFile(file));
        }
        for (int col = 0; col < 5; ++col) {
            for (int row = 0; row < 5; ++row) {
                QualityReport::FileCounts& part = parts[col < 3 ? 0 : 1];
                double x = 10.0 * col + 2.0;
                double y = 50.0 - (10.0 * row + 2.0);
                int numPulses = (col == 3 && row == 2) ? 1 : 4;
                for (int pulse_i = 0; pulse_i < numPulses; ++pulse_i) {
                    report.AddPoint(part, MakePoint(x, y, 1, 1, 7));
                }
                // a later return of another line, and ground only in the upper left quarter of each cell
                if (col == 1) report.AddPoint(part, MakePoint(x, y, 2, 1, 300));
                report.AddPoint(part, MakePoint(x, y, 2, 2, 7));
            }
        }
        // the same source again in the same cell, from the other file's window
        report.AddPoint(parts[1], MakePoint(29.5, 25.0, 2, 1, 7));
        report.Merge(std::move(parts[isReversed ? 1 : 0]));
        report.Merge(std::move(parts[isReversed ? 0 : 1]));
        report.Finish(1.0, {4.0, 0.0});

        const QualitySummary& summary = report.Summary();
        CHECK(summary.interiorCells == 9 && summary.edgeCells == 16, failures);
        CHECK(summary.compliantCells == 8, failures);
        CHECK(summary.groundCells == 36 && summary.groundVoidCells == 27, failures);
        CHECK(summary.flightlineCells == 25 && summary.multiFlightlineCells == 5, failures);
        CHECK(report.PulseDensity()[pulseGrid.Index(3, 2)] == 1.0f, failures);
        CHECK(report.FlightlineCount()[pulseGrid.Index(1, 0)] == 2.0f, failures);
        CHECK(report.FlightlineCount()[pulseGrid.Index(2, 2)] == 1.0f, failures);
        CHECK(report.GroundReturns()[groundGrid.Index(0, 0)] == 1.0f, failures);
        CHECK(report.GroundReturns()[groundGrid.Index(1, 0)] == 0.0f, failures);
    }

    // 100 pulses on a 10 m cell held in survey feet are 1 pulse per square meter
    const double side = 10.0 / kSurveyFoot;
    const OutputGrid feetGrid = OutputGrid::ForExtent({0.0, 0.0, side, side}, side, false);
    QualityReport feet(feetGrid, feetGrid, false);
    QualityReport::FileCounts counts = feet.StartFile({"f", {0.0, 0.0, side, side}, 1});
    for (int pulse_i = 0; pulse_i < 100; ++pulse_i) {
        feet.AddPoint(counts, MakePoint(5.0, 5.0, 1, 1, 1));
    }
    feet.Merge(std::move(counts));
    feet.Finish(std::pow(side * kSurveyFoot, 2.0), {8.0, 0.01});
    CHECK(std::abs(feet.PulseDensity()[0] - 1.0f) < 1e-6f, failures);
    CHECK(feet.Summary().groundCells == 0, failures);
    return failures;
}

int TestIntensityImage() {
    int failures = 0;
    const OutputGrid grid = OutputGrid::ForExtent({0.0, 0.0, 3.0, 2.0}, 1.0, false);
    IntensityImage image(grid);
    IntensityImage::FileSums first = image.StartFile({"a", {0.0, 0.0, 1.5, 2.0}, 1});
    IntensityImage::FileSums second = image.StartFile({"b", {1.0, 0.0, 3.0, 2.0}, 1});
    image.AddReturn(first, 1.2, 1.5, 65535);
    image.AddReturn(first, 1.3, 1.5, 65535);
    image.AddReturn(second, 1.4, 1.5, 65532);
    image.AddReturn(second, 2.5, 0.5, 0);
    image.Merge(std::move(second));
    image.Merge(std::move(first));
    std::vector<float> mean = image.Mean();
    CHECK(mean[grid.Index(1, 0)] == 65534.0f, failures);
    CHECK(mean[grid.Index(2, 1)] == 0.0f, failures);   // intensity 0 is a value, not a gap
    CHECK(mean[grid.Index(0, 0)] == kRasterNoData, failures);
    CHECK(image.NumReturns() == 4, failures);
    return failures;
}

// The median the plain way, to check the faster version against.
std::vector<LineSample> SimpleMovingMedian(const std::vector<LineSample>& samples, double halfWindow) {
    std::vector<LineSample> smoothed;
    for (const LineSample& center : samples) {
        std::vector<double> x, y;
        for (const LineSample& sample : samples) {
            if (sample.time >= center.time - halfWindow && sample.time <= center.time + halfWindow) {
                x.push_back(sample.x);
                y.push_back(sample.y);
            }
        }
        std::sort(x.begin(), x.end());
        std::sort(y.begin(), y.end());
        smoothed.push_back({x[x.size() / 2], y[y.size() / 2], center.time});
    }
    return smoothed;
}

int TestFlightlineGeometry() {
    int failures = 0;

    // 1. hull and area, with a point inside and one on an edge
    std::vector<LineSample> hull = ConvexHull({{0, 0, 0}, {10, 0, 0}, {5, 5, 0}, {10, 10, 0}, {0, 10, 0}, {5, 0, 0}});
    CHECK(hull.size() == 5, failures);
    CHECK(RingArea(hull) == 100.0, failures);

    // 2. moving median: the same as the plain version, with ties and uneven times
    std::vector<LineSample> samples;
    for (int sample_i = 0; sample_i < 500; ++sample_i) {
        double scatter = static_cast<double>((sample_i * 7919) % 101);
        samples.push_back({10.0 * sample_i + scatter, std::floor(scatter / 10.0), 0.01 * (sample_i - sample_i % 3) + (sample_i > 250 ? 5.0 : 0.0)});
    }
    for (double halfWindow : {0.0, 0.03, 0.25, 100.0}) {
        std::vector<LineSample> fast = MovingMedian(samples, halfWindow);
        std::vector<LineSample> plain = SimpleMovingMedian(samples, halfWindow);
        bool isSame = fast.size() == plain.size();
        for (size_t sample_i = 0; isSame && sample_i < fast.size(); ++sample_i) {
            isSame = fast[sample_i].x == plain[sample_i].x && fast[sample_i].y == plain[sample_i].y;
        }
        CHECK(isSame, failures);
    }

    // 3. thinning keeps both ends
    std::vector<LineSample> path;
    for (int sample_i = 0; sample_i <= 25; ++sample_i) {
        path.push_back({10.0 * sample_i, 0.0, static_cast<double>(sample_i)});
    }
    std::vector<LineSample> thinned = ThinByDistance(path, 100.0);
    CHECK(thinned.size() == 4 && thinned[1].x == 100.0 && thinned[2].x == 200.0 && thinned[3].x == 250.0, failures);
    return failures;
}

int TestFlightlineCollector() {
    int failures = 0;

    // a straight line 2000 m long in survey feet, 10 m wide, in two files;
    // source 9 has no GPS time and source 11 is a single return
    auto fill = [](const FlightlineCollector& collector, FlightlineCollector::FileLines& lines, int from, int to) {
        for (int pulse_i = from; pulse_i < to; ++pulse_i) {
            double along = 0.01 * pulse_i / kSurveyFoot;
            double across = 10.0 / kSurveyFoot * ((pulse_i * 7919LL) % 10007) / 10006.0;
            collector.AddPoint(lines, MakePoint(along, across, 1, 1, 5, 1000.0 + 0.0002 * pulse_i));
            collector.AddPoint(lines, MakePoint(along, across, 2, 1, 5, 1.0));
            if (pulse_i % 10 == 0) collector.AddPoint(lines, MakePoint(along, across, 1, 1, 9));
        }
    };
    for (size_t maxSamples : {size_t(1000000), size_t(500)}) {
        FlightlineCollector collector(maxSamples);
        FlightlineCollector::FileLines first, second;
        fill(collector, first, 0, 100000);
        fill(collector, second, 100000, 200000);
        collector.AddPoint(second, MakePoint(50.0, 60.0, 1, 1, 11, 1000.0));
        collector.Merge(std::move(first));
        collector.Merge(std::move(second));
        std::vector<Flightline> lines = collector.Finish(kSurveyFoot, 3);

        CHECK(lines.size() == 3, failures);
        if (lines.size() != 3) return failures;
        CHECK(lines[0].sourceId == 5 && lines[0].numPoints == 200000 && lines[0].hasGpsTime, failures);
        CHECK(lines[0].startTime == 1000.0 && std::abs(lines[0].endTime - 1039.9998) < 1e-9, failures);
        CHECK(std::abs(lines[0].areaSquareMeters - 20000.0) < 400.0, failures);
        // the smoothed line wanders across the swath, and more so with few samples
        CHECK(lines[0].lengthMeters > 1900.0 && lines[0].lengthMeters < (maxSamples > 500 ? 2010.0 : 2100.0), failures);
        CHECK(lines[0].centerlines.size() == 1 && lines[0].centerlines[0].size() > 15 && lines[0].centerlines[0].size() < 45, failures);
        CHECK(lines[1].sourceId == 9 && !lines[1].hasGpsTime && lines[1].startTime == 0.0, failures);
        CHECK(lines[1].centerlines.empty() && lines[1].areaSquareMeters > 18000.0, failures);
        CHECK(lines[2].numPoints == 1 && lines[2].areaSquareMeters == 0.0 && lines[2].outline.size() == 5, failures);
    }
    return failures;
}

int TestSparseFlightlineCenterlines() {
    int failures = 0;

    // 1. two passes separated by a large time gap (5 s, 1000 m apart) must
    //    produce two separate centerline parts instead of one false bridge
    {
        FlightlineCollector collector;
        FlightlineCollector::FileLines lines;
        for (int pulse_i = 0; pulse_i < 2000; ++pulse_i) {
            double x = 0.05 * pulse_i; // 0 to 100 m
            collector.AddPoint(lines, MakePoint(x, 0.0, 1, 1, 7, 100.0 + 0.001 * pulse_i));
        }
        for (int pulse_i = 0; pulse_i < 2000; ++pulse_i) {
            double x = 1100.0 + 0.05 * pulse_i; // 1100 to 1200 m
            collector.AddPoint(lines, MakePoint(x, 0.0, 1, 1, 7, 107.0 + 0.001 * pulse_i));
        }
        collector.Merge(std::move(lines));
        std::vector<Flightline> result = collector.Finish(1.0, 1);
        CHECK(result.size() == 1, failures);
        if (result.size() == 1) {
            CHECK(result[0].centerlines.size() == 2, failures);
            // Without splitting, the 1000 m gap would push total length past 1100 m.
            CHECK(result[0].lengthMeters > 140.0 && result[0].lengthMeters < 210.0, failures);
        }
    }

    // 2. two passes with close timestamps (< kSmoothingWindowSeconds) but a
    //    large spatial jump (1000 m) must also split into separate parts
    {
        FlightlineCollector collector;
        FlightlineCollector::FileLines lines;
        for (int pulse_i = 0; pulse_i < 2000; ++pulse_i) {
            double x = 0.05 * pulse_i; // 0 to 100 m over 1.0 s
            collector.AddPoint(lines, MakePoint(x, 0.0, 1, 1, 8, 200.0 + 0.0005 * pulse_i));
        }
        for (int pulse_i = 0; pulse_i < 2000; ++pulse_i) {
            double x = 1100.0 + 0.05 * pulse_i; // 1100 to 1200 m, only 0.1 s later
            collector.AddPoint(lines, MakePoint(x, 0.0, 1, 1, 8, 201.1 + 0.0005 * pulse_i));
        }
        collector.Merge(std::move(lines));
        std::vector<Flightline> result = collector.Finish(1.0, 1);
        CHECK(result.size() == 1, failures);
        if (result.size() == 1) {
            CHECK(result[0].centerlines.size() == 2, failures);
            // Without splitting, the 1000 m jump would push total length past 1100 m.
            CHECK(result[0].lengthMeters > 140.0 && result[0].lengthMeters < 210.0, failures);
        }
    }

    // 3. isolated sparse samples all past kSmoothingWindowSeconds produce
    //    no centerline segments while keeping the flightline extent
    {
        FlightlineCollector collector;
        FlightlineCollector::FileLines lines;
        for (int i = 0; i < 400; ++i) {
            collector.AddPoint(lines, MakePoint(100.0 * i, 0.0, 1, 1, 9, 500.0 + 10.0 * i));
        }
        collector.Merge(std::move(lines));
        std::vector<Flightline> result = collector.Finish(1.0, 1);
        CHECK(result.size() == 1, failures);
        if (result.size() == 1) {
            CHECK(result[0].hasGpsTime, failures);
            CHECK(result[0].centerlines.empty(), failures);
            CHECK(result[0].lengthMeters == 0.0, failures);
            CHECK(!result[0].outline.empty(), failures);
        }
    }

    return failures;
}

} // namespace

int RunAcquisitionTests() {
    std::cout << "Acquisition product tests (quality report, flightlines, intensity image)\n";
    int failures = 0;
    failures += TestLengthOption();
    failures += TestGrid();
    failures += TestRunInOrder();
    failures += TestQualityReport();
    failures += TestIntensityImage();
    failures += TestFlightlineGeometry();
    failures += TestFlightlineCollector();
    failures += TestSparseFlightlineCenterlines();
    if (failures == 0) std::cout << "  all passed\n";
    return failures;
}
