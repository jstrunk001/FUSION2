// flightlines.cpp : one center line and one outline per flightline (point
// source ID), written to a GeoPackage. The line building is in
// fusion/acquisition/Flightlines.h.
#include "fusion/acquisition/Flightlines.h"
#include "fusion/acquisition/PointFileRun.h"
#include "fusion/cli/ArgumentParser.h"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>

using namespace fusion::acquisition;

namespace {

int Fail(const std::string& message) {
    std::cerr << "Error: " << message << "\n";
    return kExitCouldNotRun;
}

int Run(int argc, char* argv[]) {
    // 1. options
    fusion::cli::ArgumentParser parser("flightlines",
        "Draws each flightline of a lidar acquisition: layers \"centerlines\" and \"extents\" in a GeoPackage, one feature per point source ID");
    parser.SetPositionalArgsUsage("<input.las/laz or directory>");
    parser.AddOption("output", "Path of the GeoPackage (.gpkg) to write; lengths are in meters and areas in square meters", "flightlines.gpkg");
    RunOptions::Register(parser);
    if (!parser.Parse(argc, argv)) {
        return kExitGood;
    }
    RunOptions options;
    std::string error;
    if (!RunOptions::FromParser(parser, options, error)) {
        return Fail(error);
    }
    std::filesystem::path outputPath = *parser.GetOption("output");
    if (outputPath.extension() != ".gpkg") {
        return Fail("/output must end in .gpkg");
    }

    // 2. inputs and coordinate system
    RunInputs inputs;
    if (!PrepareInputs(options, inputs, error)) {
        return Fail(error);
    }
    PrintInputSummary("Flightlines", inputs);
    if (inputs.isGeographic) {
        return Fail("the points are in degrees (" + inputs.pointsCrs.Name() + "), so lengths cannot be computed; give a projected system with /outcrs");
    }

    // 3. collect the returns, then build and write the lines
    FlightlineCollector collector;
    ReadAllFiles<FlightlineCollector::FileLines>(
        inputs, options,
        [](size_t) { return FlightlineCollector::FileLines(); },
        [&](FlightlineCollector::FileLines& lines, const fusion::lidar::PointRecord& point) { collector.AddPoint(lines, point); },
        [&](FlightlineCollector::FileLines&& lines) { collector.Merge(std::move(lines)); });
    std::vector<Flightline> lines = collector.Finish(inputs.metersPerUnit, options.numThreads);
    if (lines.empty()) {
        ReportDamagedFiles("Flightlines", inputs);
        return Fail("no first returns were found, so there is no flightline to draw");
    }
    if (!WriteFlightlines(outputPath, lines, inputs.pointsCrs.WKT(), error)) {
        return Fail(error);
    }

    // 4. say what was written
    size_t numUntimed = static_cast<size_t>(std::count_if(lines.begin(), lines.end(), [](const Flightline& line) { return !line.hasGpsTime; }));
    std::cout << "[Flightlines] " << lines.size() << " flightline(s) written to " << outputPath.string() << "\n";
    if (numUntimed > 0) {
        std::cout << "[Flightlines] " << numUntimed << " flightline(s) have no GPS time, so they have an extent but no center line\n";
    }
    return ReportDamagedFiles("Flightlines", inputs);
}

} // namespace

int main(int argc, char* argv[]) {
    try {
        return Run(argc, argv);
    } catch (const std::exception& problem) {
        return Fail(problem.what());
    }
}
