#include "fusion/cli/GridOriginOptions.h"

#include <cstdlib>
#include <sstream>
#include <vector>

namespace fusion::cli {

namespace {

bool ParseStrictDoubleList(const std::string& text, size_t expectedCount, std::vector<double>& out) {
    out.clear();
    if (text.empty()) {
        return false;
    }
    size_t start = 0;
    while (true) {
        size_t comma = text.find(',', start);
        std::string part = (comma == std::string::npos) ? text.substr(start) : text.substr(start, comma - start);
        if (part.empty()) {
            return false;
        }
        char* end = nullptr;
        double value = std::strtod(part.c_str(), &end);
        if (end != part.c_str() + part.size() || !std::isfinite(value)) {
            return false;
        }
        out.push_back(value);
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1;
    }
    return out.size() == expectedCount;
}

} // namespace

void GridOriginOptions::RegisterOptions(ArgumentParser& parser, bool registerExtent) {
    parser.AddOption(
        "gridorigin",
        "Anchor point X,Y for cell edges so neighboring tiles line up on one grid (cell edges fall at X + k*cellsize and Y + m*cellsize)");
    if (registerExtent) {
        parser.AddOption(
            "extent",
            "Fixed output grid extent LLX,LLY,URX,URY; cells start at the upper left corner (LLX, URY)");
    }
}

bool GridOriginOptions::FromParser(const ArgumentParser& parser, GridOriginOptions& out, std::string& error) {
    out = GridOriginOptions();
    error.clear();

    const bool hasOriginOpt = parser.WasExplicit("gridorigin");
    const bool hasExtentOpt = parser.WasExplicit("extent");
    if (hasOriginOpt && hasExtentOpt) {
        error = "/gridorigin and /extent cannot be used together; /extent already fixes the grid origin at its upper left corner";
        return false;
    }

    if (hasOriginOpt) {
        std::vector<double> values;
        const std::string raw = parser.GetOption("gridorigin").value_or("");
        if (!ParseStrictDoubleList(raw, 2, values)) {
            error = "/gridorigin must be two finite numbers X,Y (for example /gridorigin:0,0)";
            return false;
        }
        out.hasOrigin = true;
        out.originX = values[0];
        out.originY = values[1];
    }

    if (hasExtentOpt) {
        std::vector<double> values;
        const std::string raw = parser.GetOption("extent").value_or("");
        if (!ParseStrictDoubleList(raw, 4, values) || values[0] >= values[2] || values[1] >= values[3]) {
            error = "/extent must be four finite numbers LLX,LLY,URX,URY with LLX < URX and LLY < URY";
            return false;
        }
        out.hasExtent = true;
        out.extentMinX = values[0];
        out.extentMinY = values[1];
        out.extentMaxX = values[2];
        out.extentMaxY = values[3];
    }

    return true;
}

GridBounds GridOriginOptions::ComputeGrid(double dataMinX, double dataMinY, double dataMaxX, double dataMaxY,
                                          double cellSize) const {
    GridBounds g;

    if (hasExtent) {
        // 1. Fixed extent: upper-left corner is exact and cell count covers the box.
        constexpr double kTol = 1e-6;
        g.minX = extentMinX;
        g.maxY = extentMaxY;
        g.cols = (std::max)(1, static_cast<int>(std::llround(std::ceil((extentMaxX - extentMinX) / cellSize - kTol))));
        g.rows = (std::max)(1, static_cast<int>(std::llround(std::ceil((extentMaxY - extentMinY) / cellSize - kTol))));
        g.maxX = g.minX + g.cols * cellSize;
        g.minY = g.maxY - g.rows * cellSize;
        return g;
    }

    if (hasOrigin) {
        // 2. Shared grid origin: snap outward to the cell lattice anchored at (originX, originY).
        // Use a tiny tolerance (1e-9 cell) to guard only against floating-point rounding drift.
        constexpr double kTol = 1e-9;
        double firstCol = std::floor((dataMinX - originX) / cellSize + kTol);
        double lastCol = std::ceil((dataMaxX - originX) / cellSize - kTol);
        double firstRow = std::floor((dataMinY - originY) / cellSize + kTol);
        double lastRow = std::ceil((dataMaxY - originY) / cellSize - kTol);
        if (lastCol <= firstCol) lastCol = firstCol + 1.0;
        if (lastRow <= firstRow) lastRow = firstRow + 1.0;
        g.minX = originX + firstCol * cellSize;
        g.maxX = originX + lastCol * cellSize;
        g.minY = originY + firstRow * cellSize;
        g.maxY = originY + lastRow * cellSize;
        g.cols = (std::max)(1, static_cast<int>(std::llround(lastCol - firstCol)));
        g.rows = (std::max)(1, static_cast<int>(std::llround(lastRow - firstRow)));
        return g;
    }

    // 3. Neither option set: preserve existing single-file behavior anchored at (dataMinX, dataMaxY).
    g.minX = dataMinX;
    g.minY = dataMinY;
    g.maxX = dataMaxX;
    g.maxY = dataMaxY;
    g.cols = (std::max)(1, static_cast<int>(std::ceil((dataMaxX - dataMinX) / cellSize)));
    g.rows = (std::max)(1, static_cast<int>(std::ceil((dataMaxY - dataMinY) / cellSize)));
    return g;
}

} // namespace fusion::cli
