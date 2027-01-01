// Adapted from Lazuli's QaHandler (lazuli/src/run), which derives from
// Lapis (https://github.com/jontkane/Lapis), BSD 3-clause license, copyright
// University of Washington; the full notice is in lazuli/LICENSE.txt and NOTICE.md.
#ifndef FUSION_ACQUISITION_QUALITYREPORT_H
#define FUSION_ACQUISITION_QUALITYREPORT_H

#include "fusion/acquisition/OutputGrid.h"
#include "fusion/lidar/LASPointCloud.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace fusion::acquisition {

struct QualityTargets {
    double pulseDensity{8.0};   // pulses per square meter
    double tolerance{0.01};     // fraction below the target still accepted

    double MinimumDensity() const { return pulseDensity * (1.0 - tolerance); }
};

// Cell counts of the summary table. A pulse cell is "interior" when it and
// its four neighbors (north, south, east, west) all hold pulses; cells at the
// edge of the coverage are only partly flown, so they are left out of the
// density and void tests.
struct QualitySummary {
    uint64_t interiorCells{0};
    uint64_t edgeCells{0};            // cells with pulses that are not interior
    uint64_t compliantCells{0};       // interior cells at or above the minimum density
    uint64_t groundCells{0};          // ground cells whose center lies in an interior cell
    uint64_t groundVoidCells{0};      // those with no ground return
    uint64_t flightlineCells{0};      // pulse-grid cells with any return
    uint64_t multiFlightlineCells{0}; // those with two or more source IDs

    double CompliantPercent() const { return Percent(compliantCells, interiorCells); }
    double GroundVoidPercent() const { return Percent(groundVoidCells, groundCells); }
    static double Percent(uint64_t part, uint64_t whole) {
        return whole == 0 ? 0.0 : 100.0 * static_cast<double>(part) / static_cast<double>(whole);
    }
};

// Counts pulses (first returns), ground returns (class 2), and flightlines
// (different point source IDs) per cell. Each file is counted on its own, then
// added to the totals, so files can be read at the same time.
class QualityReport {
public:
    // What one file adds to the totals.
    struct FileCounts {
        CellWindow pulseWindow;
        CellWindow groundWindow;
        std::vector<uint32_t> pulses;
        std::vector<uint32_t> ground;
        std::vector<uint32_t> lastSource;    // last source ID seen in each cell, plus one
        std::vector<uint64_t> sourceCells;   // window cell and source ID, packed in one number
        size_t compactAt{0};
    };

    // Memory per cell: the count and the output value of each raster, and for
    // the pulse grid also the interior mark and room for two flightlines.
    static constexpr double kBytesPerPulseCell = 4 + 4 + 4 + 1 + 16;
    static constexpr double kBytesPerGroundCell = 4 + 4;

    QualityReport(const OutputGrid& pulseGrid, const OutputGrid& groundGrid, bool countGround);

    FileCounts StartFile(const InputFile& file) const;
    void AddPoint(FileCounts& counts, const fusion::lidar::PointRecord& point) const;
    void Merge(FileCounts&& counts);

    // True until a point has been counted.
    bool IsEmpty() const;

    // Fills the rasters and the summary from the totals. cellAreaM2 is the area
    // of a pulse cell in square meters. Cells without pulses or ground returns
    // are 0; cells with no return at all are NoData in the flightline raster.
    void Finish(double cellAreaM2, const QualityTargets& targets);

    const std::vector<float>& PulseDensity() const { return m_pulseDensity; }
    const std::vector<float>& GroundReturns() const { return m_groundReturns; }
    const std::vector<float>& FlightlineCount() const { return m_flightlineCount; }
    const QualitySummary& Summary() const { return m_summary; }

private:
    OutputGrid m_pulseGrid;
    OutputGrid m_groundGrid;
    bool m_countGround;
    std::vector<uint32_t> m_pulses;
    std::vector<uint32_t> m_ground;
    // per row of the pulse grid: sorted (column, source ID) pairs, each once
    std::vector<std::vector<uint64_t>> m_sourcesByRow;
    std::vector<float> m_pulseDensity;
    std::vector<float> m_groundReturns;
    std::vector<float> m_flightlineCount;
    QualitySummary m_summary;
};

// Writes the summary as a CSV with the same rows and columns as Lazuli's
// qa_summary.csv (metric, value, total_cells, note). Written under a partial
// name and renamed. groundLabel is empty when ground returns were not counted,
// and the two ground rows are then left out.
bool WriteQualitySummary(const std::filesystem::path& path, const QualitySummary& summary, const QualityTargets& targets,
                         const std::string& pulseLabel, const std::string& groundLabel, std::string& error);

} // namespace fusion::acquisition

#endif // FUSION_ACQUISITION_QUALITYREPORT_H
