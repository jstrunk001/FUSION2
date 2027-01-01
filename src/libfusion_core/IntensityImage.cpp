// Adapted from Lazuli's FineIntHandler (lazuli/src/run), which derives from
// Lapis (https://github.com/jontkane/Lapis), BSD 3-clause license, copyright
// University of Washington; the full notice is in lazuli/LICENSE.txt and NOTICE.md.
#include "fusion/acquisition/IntensityImage.h"

#include <numeric>

namespace fusion::acquisition {

IntensityImage::IntensityImage(const OutputGrid& grid)
    : m_grid(grid), m_sum(grid.NumCells(), 0), m_count(grid.NumCells(), 0) {}

IntensityImage::FileSums IntensityImage::StartFile(const InputFile& file) const {
    FileSums sums;
    sums.window = CellWindow::ForFile(file, m_grid);
    sums.sum.assign(sums.window.NumCells(), 0);
    sums.count.assign(sums.window.NumCells(), 0);
    return sums;
}

void IntensityImage::AddReturn(FileSums& sums, double x, double y, uint16_t intensity) const {
    int64_t col = 0;
    int64_t row = 0;
    size_t cell = 0;
    if (m_grid.FindCell(x, y, col, row) && sums.window.Find(col, row, cell)) {
        sums.sum[cell] += intensity;
        sums.count[cell]++;
    }
}

void IntensityImage::Merge(FileSums&& sums) {
    for (int64_t row = 0; row < sums.window.rows; ++row) {
        size_t from = static_cast<size_t>(row) * static_cast<size_t>(sums.window.cols);
        size_t to = m_grid.Index(sums.window.col0, sums.window.row0 + row);
        for (size_t col = 0; col < static_cast<size_t>(sums.window.cols); ++col) {
            m_sum[to + col] += sums.sum[from + col];
            m_count[to + col] += sums.count[from + col];
        }
    }
}

std::vector<float> IntensityImage::Mean() const {
    std::vector<float> mean(m_sum.size(), kRasterNoData);
    for (size_t cell_i = 0; cell_i < m_sum.size(); ++cell_i) {
        if (m_count[cell_i] > 0) {
            mean[cell_i] = static_cast<float>(static_cast<double>(m_sum[cell_i]) / static_cast<double>(m_count[cell_i]));
        }
    }
    return mean;
}

uint64_t IntensityImage::NumReturns() const {
    return std::accumulate(m_count.begin(), m_count.end(), uint64_t(0));
}

} // namespace fusion::acquisition
