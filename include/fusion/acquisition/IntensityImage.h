// Adapted from Lazuli's FineIntHandler (lazuli/src/run), which derives from
// Lapis (https://github.com/jontkane/Lapis), BSD 3-clause license, copyright
// University of Washington; the full notice is in lazuli/LICENSE.txt and NOTICE.md.
#ifndef FUSION_ACQUISITION_INTENSITYIMAGE_H
#define FUSION_ACQUISITION_INTENSITYIMAGE_H

#include "fusion/acquisition/OutputGrid.h"

#include <cstdint>
#include <vector>

namespace fusion::acquisition {

// Mean intensity of the returns in each cell. Sums are whole numbers, so the
// result is the same whatever order the files are added in.
class IntensityImage {
public:
    struct FileSums {
        CellWindow window;
        std::vector<uint64_t> sum;
        std::vector<uint32_t> count;
    };

    // Memory per grid cell: the two totals and the output value.
    static constexpr double kBytesPerCell = sizeof(uint64_t) + sizeof(uint32_t) + sizeof(float);

    explicit IntensityImage(const OutputGrid& grid);

    FileSums StartFile(const InputFile& file) const;
    void AddReturn(FileSums& sums, double x, double y, uint16_t intensity) const;
    void Merge(FileSums&& sums);

    // The mean per cell; NoData where no return fell.
    std::vector<float> Mean() const;
    uint64_t NumReturns() const;

private:
    OutputGrid m_grid;
    std::vector<uint64_t> m_sum;
    std::vector<uint32_t> m_count;
};

} // namespace fusion::acquisition

#endif // FUSION_ACQUISITION_INTENSITYIMAGE_H
