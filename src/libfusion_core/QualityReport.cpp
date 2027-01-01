// Adapted from Lazuli's QaHandler (lazuli/src/run), which derives from
// Lapis (https://github.com/jontkane/Lapis), BSD 3-clause license, copyright
// University of Washington; the full notice is in lazuli/LICENSE.txt and NOTICE.md.
#include "fusion/acquisition/QualityReport.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>

namespace fusion::acquisition {

namespace {

constexpr uint8_t kGroundClass = 2;

// Source-cell pairs held per file before duplicates are removed.
constexpr size_t kFirstCompaction = 1u << 20;

// A cell (or column) and a source ID in one number that sorts by cell, then ID.
uint64_t PackSource(uint64_t cell, uint16_t sourceId) {
    return (cell << 16) | sourceId;
}

void SortUnique(std::vector<uint64_t>& values) {
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
}

void AddWindow(const std::vector<uint32_t>& part, const CellWindow& window, const OutputGrid& grid, std::vector<uint32_t>& total) {
    for (int64_t row = 0; row < window.rows; ++row) {
        size_t from = static_cast<size_t>(row) * static_cast<size_t>(window.cols);
        size_t to = grid.Index(window.col0, window.row0 + row);
        for (size_t col = 0; col < static_cast<size_t>(window.cols); ++col) {
            total[to + col] += part[from + col];
        }
    }
}

} // namespace

QualityReport::QualityReport(const OutputGrid& pulseGrid, const OutputGrid& groundGrid, bool countGround)
    : m_pulseGrid(pulseGrid), m_groundGrid(groundGrid), m_countGround(countGround),
      m_pulses(pulseGrid.NumCells(), 0), m_ground(countGround ? groundGrid.NumCells() : 0, 0),
      m_sourcesByRow(static_cast<size_t>(pulseGrid.rows)) {}

QualityReport::FileCounts QualityReport::StartFile(const InputFile& file) const {
    FileCounts counts;
    counts.pulseWindow = CellWindow::ForFile(file, m_pulseGrid);
    counts.pulses.assign(counts.pulseWindow.NumCells(), 0);
    counts.lastSource.assign(counts.pulseWindow.NumCells(), 0);
    counts.compactAt = kFirstCompaction;
    if (m_countGround) {
        counts.groundWindow = CellWindow::ForFile(file, m_groundGrid);
        counts.ground.assign(counts.groundWindow.NumCells(), 0);
    }
    return counts;
}

void QualityReport::AddPoint(FileCounts& counts, const fusion::lidar::PointRecord& point) const {
    int64_t col = 0;
    int64_t row = 0;
    size_t cell = 0;

    // 1. pulses and flightlines use the same grid
    if (m_pulseGrid.FindCell(point.x, point.y, col, row) && counts.pulseWindow.Find(col, row, cell)) {
        if (point.returnNumber == 1) {
            counts.pulses[cell]++;
        }
        // neighboring points mostly come from one flightline, so remembering
        // the last ID per cell keeps the list of pairs short
        uint32_t source = static_cast<uint32_t>(point.pointSourceID) + 1;
        if (counts.lastSource[cell] != source) {
            counts.lastSource[cell] = source;
            counts.sourceCells.push_back(PackSource(cell, point.pointSourceID));
            if (counts.sourceCells.size() >= counts.compactAt) {
                SortUnique(counts.sourceCells);
                counts.compactAt = (std::max)(kFirstCompaction, 2 * counts.sourceCells.size());
            }
        }
    }

    // 2. ground returns have their own, finer grid
    if (m_countGround && point.classification == kGroundClass &&
        m_groundGrid.FindCell(point.x, point.y, col, row) && counts.groundWindow.Find(col, row, cell)) {
        counts.ground[cell]++;
    }
}

void QualityReport::Merge(FileCounts&& counts) {
    // 1. add the counts
    AddWindow(counts.pulses, counts.pulseWindow, m_pulseGrid, m_pulses);
    if (m_countGround) {
        AddWindow(counts.ground, counts.groundWindow, m_groundGrid, m_ground);
    }

    // 2. join the source IDs row by row; both lists are sorted
    SortUnique(counts.sourceCells);
    const uint64_t windowCols = static_cast<uint64_t>(counts.pulseWindow.cols);
    const uint64_t firstCol = static_cast<uint64_t>(counts.pulseWindow.col0);
    size_t next = 0;
    std::vector<uint64_t> fileRow;
    std::vector<uint64_t> joined;
    while (next < counts.sourceCells.size()) {
        const uint64_t localRow = (counts.sourceCells[next] >> 16) / windowCols;
        fileRow.clear();
        while (next < counts.sourceCells.size() && (counts.sourceCells[next] >> 16) / windowCols == localRow) {
            uint64_t col = (counts.sourceCells[next] >> 16) % windowCols + firstCol;
            fileRow.push_back(PackSource(col, static_cast<uint16_t>(counts.sourceCells[next] & 0xFFFF)));
            ++next;
        }
        std::vector<uint64_t>& totalRow = m_sourcesByRow[static_cast<size_t>(counts.pulseWindow.row0) + static_cast<size_t>(localRow)];
        joined.clear();
        std::set_union(totalRow.begin(), totalRow.end(), fileRow.begin(), fileRow.end(), std::back_inserter(joined));
        totalRow.assign(joined.begin(), joined.end());
    }
}

bool QualityReport::IsEmpty() const {
    return std::all_of(m_sourcesByRow.begin(), m_sourcesByRow.end(),
                       [](const std::vector<uint64_t>& row) { return row.empty(); });
}

void QualityReport::Finish(double cellAreaM2, const QualityTargets& targets) {
    m_summary = QualitySummary();
    const int64_t rows = m_pulseGrid.rows;
    const int64_t cols = m_pulseGrid.cols;

    // 1. interior cells: pulses here and in all four neighbors. Outside the grid counts as no pulses.
    auto hasPulse = [&](int64_t col, int64_t row) {
        return col >= 0 && col < cols && row >= 0 && row < rows && m_pulses[m_pulseGrid.Index(col, row)] > 0;
    };
    std::vector<uint8_t> isInterior(m_pulseGrid.NumCells(), 0);
    for (int64_t row = 0; row < rows; ++row) {
        for (int64_t col = 0; col < cols; ++col) {
            isInterior[m_pulseGrid.Index(col, row)] = hasPulse(col, row) && hasPulse(col, row - 1) && hasPulse(col, row + 1) &&
                                                      hasPulse(col - 1, row) && hasPulse(col + 1, row);
        }
    }

    // 2. pulse density, tested against the minimum on interior cells only
    const float minimumDensity = static_cast<float>(targets.MinimumDensity());
    m_pulseDensity.assign(m_pulseGrid.NumCells(), 0.0f);
    for (size_t cell_i = 0; cell_i < m_pulses.size(); ++cell_i) {
        if (m_pulses[cell_i] == 0) {
            continue;
        }
        float density = static_cast<float>(static_cast<double>(m_pulses[cell_i]) / cellAreaM2);
        m_pulseDensity[cell_i] = density;
        if (isInterior[cell_i]) {
            m_summary.interiorCells++;
            if (density >= minimumDensity) {
                m_summary.compliantCells++;
            }
        }else{
            m_summary.edgeCells++;
        }
    }

    // 3. ground returns; a void is an empty ground cell whose center lies in an interior pulse cell
    m_groundReturns.assign(m_ground.begin(), m_ground.end());
    if (m_countGround) {
        for (int64_t row = 0; row < m_groundGrid.rows; ++row) {
            for (int64_t col = 0; col < m_groundGrid.cols; ++col) {
                int64_t pulseCol = 0;
                int64_t pulseRow = 0;
                if (!m_pulseGrid.FindCell(m_groundGrid.CenterX(col), m_groundGrid.CenterY(row), pulseCol, pulseRow) ||
                    !isInterior[m_pulseGrid.Index(pulseCol, pulseRow)]) {
                    continue;
                }
                m_summary.groundCells++;
                if (m_ground[m_groundGrid.Index(col, row)] == 0) {
                    m_summary.groundVoidCells++;
                }
            }
        }
    }

    // 4. flightlines per cell
    m_flightlineCount.assign(m_pulseGrid.NumCells(), kRasterNoData);
    for (int64_t row = 0; row < rows; ++row) {
        const std::vector<uint64_t>& sources = m_sourcesByRow[static_cast<size_t>(row)];
        size_t first = 0;
        while (first < sources.size()) {
            const uint64_t col = sources[first] >> 16;
            size_t last = first;
            while (last < sources.size() && (sources[last] >> 16) == col) {
                ++last;
            }
            const size_t numLines = last - first;
            m_flightlineCount[m_pulseGrid.Index(static_cast<int64_t>(col), row)] = static_cast<float>(numLines);
            m_summary.flightlineCells++;
            if (numLines >= 2) {
                m_summary.multiFlightlineCells++;
            }
            first = last;
        }
    }
}

bool WriteQualitySummary(const std::filesystem::path& path, const QualitySummary& summary, const QualityTargets& targets,
                         const std::string& pulseLabel, const std::string& groundLabel, std::string& error) {
    std::filesystem::path partialPath = path;
    partialPath += ".partial";
    {
        std::ofstream csv(partialPath);
        csv.precision(8);
        const uint64_t dataCells = summary.interiorCells + summary.edgeCells;
        const double minimum = targets.MinimumDensity();
        csv << "metric,value,total_cells,note\n";

        // 1. coverage
        csv << "total_data_cells," << dataCells << "," << dataCells << "," << pulseLabel
            << " cells with at least one pulse (includes partial-coverage edge cells)\n";
        csv << "interior_data_cells," << summary.interiorCells << "," << summary.interiorCells << "," << pulseLabel
            << " cells with pulses AND all 4 N/S/E/W neighbors covered; the denominator for pulse-density compliance\n";
        csv << "edge_cells_excluded," << summary.edgeCells << "," << summary.edgeCells << "," << pulseLabel
            << " cells with pulses but a missing N/S/E/W neighbor; excluded from compliance to avoid partial-coverage bias\n";

        // 2. pulse density against the target
        csv << "pulse_density_compliant_cells," << summary.compliantCells << "," << summary.interiorCells
            << ",interior cells with density >= " << minimum << " pulses/m^2; denominator = interior_data_cells\n";
        csv << "pulse_density_compliance_pct," << summary.CompliantPercent() << "," << summary.interiorCells
            << ",target>=" << targets.pulseDensity << " pulses/m^2 (tol -" << 100.0 * targets.tolerance
            << "%); compliant = density >= " << minimum << " pulses/m^2; denominator = interior_data_cells\n";

        // 3. ground returns
        if (!groundLabel.empty()) {
            csv << "ground_void_cells," << summary.groundVoidCells << "," << summary.groundCells << ",cellsize=" << groundLabel
                << "; cells with zero class-2 returns; denominator = ground cells whose parent " << pulseLabel << " cell is interior\n";
            csv << "ground_void_pct," << summary.GroundVoidPercent() << "," << summary.groundCells << ",cellsize=" << groundLabel
                << "; denominator = ground cells whose parent " << pulseLabel << " cell is interior\n";
        }

        // 4. flightline overlap
        csv << "multi_flightline_cells," << summary.multiFlightlineCells << "," << summary.flightlineCells
            << ",cells with >=2 distinct point source IDs; denominator = cells with flightline coverage\n";
        csv.close();
        if (!csv) {
            error = "could not write " + partialPath.string();
            return false;
        }
    }
    std::error_code renameError;
    std::filesystem::rename(partialPath, path, renameError);
    if (renameError) {
        error = "could not rename " + partialPath.string() + " to " + path.string() + ": " + renameError.message();
        return false;
    }
    return true;
}

} // namespace fusion::acquisition
