// qareport.cpp : acquisition quality report -- pulse density, ground returns,
// and flightline count rasters, with a summary table. The counting and the
// definitions are in fusion/acquisition/QualityReport.h.
#include "fusion/acquisition/OutputGrid.h"
#include "fusion/acquisition/PointFileRun.h"
#include "fusion/acquisition/QualityReport.h"
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/LengthOption.h"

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
    fusion::cli::ArgumentParser parser("qareport",
        "Checks a lidar acquisition: pulse density, ground returns, and flightlines per cell, with a summary against a target density");
    parser.SetPositionalArgsUsage("<input.las/laz or directory>");
    parser.AddOption("outdir", "Folder for PulseDensity_<cell>.tif, GroundReturns_<cell>.tif, Flightlines_<cell>.tif, and qa_summary.csv", ".");
    parser.AddOption("cellsize", "Cell size of the pulse density and flightline rasters, in units of the output coordinate system, or with a unit: 10m, 30ft, 30usft", "10m");
    parser.AddOption("groundcell", "Cell size of the ground return raster, in units of the output coordinate system, or with a unit: 2m, 6ft, 6usft", "2m");
    parser.AddOption("target", "Target pulse density, in pulses per square meter", "8");
    parser.AddOption("tolerance", "How far below /target a cell may fall and still pass, as a fraction from 0 to less than 1 (0.01 is 1 percent)", "0.01");
    parser.AddFlag("noground", "Do not make the ground return raster or count ground voids");
    RunOptions::Register(parser);
    RegisterMaxMemory(parser);
    if (!parser.Parse(argc, argv)) {
        return kExitGood;
    }
    RunOptions options;
    QualityTargets targets;
    fusion::cli::LengthOption pulseCell;
    fusion::cli::LengthOption groundCell;
    double maxMemoryGB = 0.0;
    std::string error;
    if (!RunOptions::FromParser(parser, options, error) ||
        !fusion::cli::LengthOption::Parse("cellsize", *parser.GetOption("cellsize"), pulseCell, error) ||
        !fusion::cli::LengthOption::Parse("groundcell", *parser.GetOption("groundcell"), groundCell, error) ||
        !ReadNumberOption(parser, "target", targets.pulseDensity, error) ||
        !ReadNumberOption(parser, "tolerance", targets.tolerance, error) ||
        !ReadMaxMemory(parser, maxMemoryGB, error)) {
        return Fail(error);
    }
    if (targets.pulseDensity <= 0.0) {
        return Fail("/target must be greater than 0");
    }
    if (targets.tolerance < 0.0 || targets.tolerance >= 1.0) {
        return Fail("/tolerance must be at least 0 and less than 1");
    }
    const bool countGround = !parser.HasFlag("noground");

    // 2. inputs and coordinate system
    RunInputs inputs;
    if (!PrepareInputs(options, inputs, error)) {
        return Fail(error);
    }
    PrintInputSummary("QAReport", inputs);
    if (inputs.isGeographic) {
        return Fail("the points are in degrees (" + inputs.pointsCrs.Name() + "), so areas cannot be computed; give a projected system with /outcrs");
    }

    // 3. grids
    const double pulseCellSize = pulseCell.InCrsUnits(inputs.metersPerUnit);
    const double groundCellSize = groundCell.InCrsUnits(inputs.metersPerUnit);
    const OutputGrid pulseGrid = OutputGrid::ForExtent(inputs.extent, pulseCellSize, inputs.hasFixedExtent);
    const OutputGrid groundGrid = OutputGrid::ForExtent(inputs.extent, groundCellSize, inputs.hasFixedExtent);
    if (!CheckGridMemory(pulseGrid, QualityReport::kBytesPerPulseCell, maxMemoryGB, error) ||
        (countGround && !CheckGridMemory(groundGrid, QualityReport::kBytesPerGroundCell, maxMemoryGB, error))) {
        return Fail(error);
    }
    const std::string pulseLabel = pulseCell.Label(inputs.metersPerUnit);
    const std::string groundLabel = countGround ? groundCell.Label(inputs.metersPerUnit) : std::string();
    std::cout << "[QAReport] Pulse grid " << pulseGrid.cols << " x " << pulseGrid.rows << " cells of " << pulseLabel << " (" << pulseCellSize << " coordinate units)";
    if (countGround) {
        std::cout << "; ground grid " << groundGrid.cols << " x " << groundGrid.rows << " cells of " << groundLabel << " (" << groundCellSize << ")";
    }
    std::cout << "\n";

    // 4. count
    QualityReport report(pulseGrid, groundGrid, countGround);
    ReadAllFiles<QualityReport::FileCounts>(
        inputs, options,
        [&](size_t file_i) { return report.StartFile(inputs.files[file_i]); },
        [&](QualityReport::FileCounts& counts, const fusion::lidar::PointRecord& point) { report.AddPoint(counts, point); },
        [&](QualityReport::FileCounts&& counts) { report.Merge(std::move(counts)); });
    if (inputs.damaged.size() > 0 && report.IsEmpty()) {
        ReportDamagedFiles("QAReport", inputs);
        return Fail("no points could be read");
    }
    const double cellSideMeters = pulseCellSize * inputs.metersPerUnit;
    report.Finish(cellSideMeters * cellSideMeters, targets);

    // 5. write the rasters and the table
    const std::filesystem::path outDir = *parser.GetOption("outdir");
    const std::string wkt = inputs.pointsCrs.WKT();
    if (!WriteGridRaster(outDir / ("PulseDensity_" + pulseLabel + ".tif"), pulseGrid, wkt, "pulses_per_m2", report.PulseDensity(), error) ||
        (countGround && !WriteGridRaster(outDir / ("GroundReturns_" + groundLabel + ".tif"), groundGrid, wkt, "ground_returns", report.GroundReturns(), error)) ||
        !WriteGridRaster(outDir / ("Flightlines_" + pulseLabel + ".tif"), pulseGrid, wkt, "flightline_count", report.FlightlineCount(), error) ||
        !WriteQualitySummary(outDir / "qa_summary.csv", report.Summary(), targets, pulseLabel, groundLabel, error)) {
        return Fail(error);
    }

    // 6. say what was found
    const QualitySummary& summary = report.Summary();
    std::cout << "[QAReport] " << summary.compliantCells << " of " << summary.interiorCells << " interior cells (" << summary.CompliantPercent()
              << "%) have at least " << targets.MinimumDensity() << " pulses per square meter; " << summary.edgeCells << " edge cells left out\n";
    if (countGround) {
        std::cout << "[QAReport] " << summary.groundVoidCells << " of " << summary.groundCells << " ground cells (" << summary.GroundVoidPercent()
                  << "%) have no ground return\n";
    }
    std::cout << "[QAReport] " << summary.multiFlightlineCells << " of " << summary.flightlineCells << " cells have two or more flightlines\n";
    return ReportDamagedFiles("QAReport", inputs);
}

} // namespace

int main(int argc, char* argv[]) {
    try {
        return Run(argc, argv);
    } catch (const std::exception& problem) {
        return Fail(problem.what());
    }
}
