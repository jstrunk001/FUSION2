#ifndef FUSION_CLI_GRIDORIGINOPTIONS_H
#define FUSION_CLI_GRIDORIGINOPTIONS_H

#include "fusion/cli/ArgumentParser.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace fusion::cli {

// Output raster grid bounds and dimensions.
struct GridBounds {
    double minX{0.0};
    double minY{0.0};
    double maxX{0.0};
    double maxY{0.0};
    int cols{1};
    int rows{1};
};

// Shared /gridorigin and /extent options for point-to-raster tools so
// neighboring tiles (or standalone runs) snap to one consistent cell lattice.
struct GridOriginOptions {
    bool hasOrigin{false};
    double originX{0.0};
    double originY{0.0};
    bool hasExtent{false};
    double extentMinX{0.0};
    double extentMinY{0.0};
    double extentMaxX{0.0};
    double extentMaxY{0.0};

    // Registers /gridorigin, and optionally /extent (pass false for tools
    // like gridmetrics that already register /extent).
    static void RegisterOptions(ArgumentParser& parser, bool registerExtent = true);

    // Parses /gridorigin and /extent if provided. Returns false with a plain
    // error message on malformed input, non-finite numbers, inverted bounds,
    // or when both /gridorigin and /extent are supplied together.
    static bool FromParser(const ArgumentParser& parser, GridOriginOptions& out, std::string& error);

    // Computes the output grid bounds and dimensions covering [dataMin, dataMax]
    // for the given positive cellSize.
    GridBounds ComputeGrid(double dataMinX, double dataMinY, double dataMaxX, double dataMaxY,
                           double cellSize) const;
};

// Maps a point (x, y) to its zero-based grid (col, row) where row 0 is at
// grid.maxY and col 0 is at grid.minX. Uses std::floor so points slightly west
// of minX or north of maxY are rejected rather than truncated into cell 0.
inline bool PointToGridCell(double x, double y, const GridBounds& grid, double cellSize,
                            int& col, int& row) {
    int c = static_cast<int>(std::floor((x - grid.minX) / cellSize));
    int r = static_cast<int>(std::floor((grid.maxY - y) / cellSize));
    const double eps = 1e-9 * cellSize;
    if (c == -1 && x >= grid.minX - eps) c = 0;
    if (r == -1 && y <= grid.maxY + eps) r = 0;
    if (c == grid.cols && x <= grid.maxX + eps) c = grid.cols - 1;
    if (r == grid.rows && y >= grid.minY - eps) r = grid.rows - 1;
    if (c < 0 || c >= grid.cols || r < 0 || r >= grid.rows) {
        return false;
    }
    col = c;
    row = r;
    return true;
}

} // namespace fusion::cli

#endif // FUSION_CLI_GRIDORIGINOPTIONS_H
