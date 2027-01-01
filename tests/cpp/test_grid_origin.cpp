#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/GridOriginOptions.h"
#include "test_assert.h"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool ParseWithArgs(const std::vector<std::string>& args,
                   fusion::cli::GridOriginOptions& out,
                   std::string& error) {
    fusion::cli::ArgumentParser parser("test_tool", "test");
    fusion::cli::GridOriginOptions::RegisterOptions(parser);
    std::vector<char*> argv;
    argv.reserve(args.size());
    for (const auto& a : args) {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    if (!parser.Parse(static_cast<int>(argv.size()), argv.data())) {
        error = "parse returned false";
        return false;
    }
    return fusion::cli::GridOriginOptions::FromParser(parser, out, error);
}

bool Near(double a, double b, double tol = 1e-9) {
    return std::fabs(a - b) <= tol;
}

} // namespace

int RunGridOriginTests() {
    using fusion::cli::GridBounds;
    using fusion::cli::GridOriginOptions;
    using fusion::cli::PointToGridCell;

    int failures = 0;
    std::cout << "GridOriginOptions tests\n";

    // 1. FromParser: valid /gridorigin and /extent, invalid combinations/inputs
    {
        GridOriginOptions opts;
        std::string err;
        CHECK(ParseWithArgs({"tool", "/gridorigin:12.5,-37.25"}, opts, err), failures);
        CHECK(opts.hasOrigin && !opts.hasExtent, failures);
        CHECK(Near(opts.originX, 12.5) && Near(opts.originY, -37.25), failures);

        CHECK(ParseWithArgs({"tool", "/extent:100,200,150,260"}, opts, err), failures);
        CHECK(opts.hasExtent && !opts.hasOrigin, failures);
        CHECK(Near(opts.extentMinX, 100.0) && Near(opts.extentMinY, 200.0)
              && Near(opts.extentMaxX, 150.0) && Near(opts.extentMaxY, 260.0), failures);

        CHECK(ParseWithArgs({"tool"}, opts, err), failures);
        CHECK(!opts.hasOrigin && !opts.hasExtent, failures);

        CHECK(!ParseWithArgs({"tool", "/gridorigin:0,0", "/extent:0,0,10,10"}, opts, err), failures);
        CHECK(err.find("cannot be used together") != std::string::npos, failures);

        CHECK(!ParseWithArgs({"tool", "/gridorigin:10"}, opts, err), failures);
        CHECK(!ParseWithArgs({"tool", "/gridorigin:10,20,30"}, opts, err), failures);
        CHECK(!ParseWithArgs({"tool", "/gridorigin:10,"}, opts, err), failures);
        CHECK(!ParseWithArgs({"tool", "/gridorigin:10,abc"}, opts, err), failures);
        CHECK(!ParseWithArgs({"tool", "/gridorigin:nan,0"}, opts, err), failures);
        CHECK(!ParseWithArgs({"tool", "/gridorigin:inf,0"}, opts, err), failures);

        CHECK(!ParseWithArgs({"tool", "/extent:10,20,10,30"}, opts, err), failures);
        CHECK(!ParseWithArgs({"tool", "/extent:10,30,20,20"}, opts, err), failures);
        CHECK(!ParseWithArgs({"tool", "/extent:10,20,30"}, opts, err), failures);
        CHECK(!ParseWithArgs({"tool", "/extent:10,20,30,nan"}, opts, err), failures);
    }

    // 2. ComputeGrid: default mode preserves dataMinX / dataMaxY anchor
    {
        GridOriginOptions opts;
        GridBounds g = opts.ComputeGrid(100.37, 200.12, 110.52, 209.85, 2.0);
        CHECK(Near(g.minX, 100.37) && Near(g.maxY, 209.85), failures);
        CHECK(g.cols == 6 && g.rows == 5, failures);
    }

    // 3. ComputeGrid: /gridorigin snaps sub-cell offsets cleanly to lattice
    {
        GridOriginOptions opts;
        opts.hasOrigin = true;
        opts.originX = 0.0;
        opts.originY = 0.0;

        // Positive offset
        GridBounds g1 = opts.ComputeGrid(500000.03, 5200000.07, 500009.94, 5200009.88, 2.0);
        CHECK(Near(g1.minX, 500000.0) && Near(g1.maxX, 500010.0), failures);
        CHECK(Near(g1.minY, 5200000.0) && Near(g1.maxY, 5200010.0), failures);
        CHECK(g1.cols == 5 && g1.rows == 5, failures);

        // Real point 0.001 west of a grid line expands one cell west (not clipped)
        GridBounds g2 = opts.ComputeGrid(499999.999, 5200000.0, 500004.0, 5200004.0, 2.0);
        CHECK(Near(g2.minX, 499998.0) && Near(g2.maxX, 500004.0), failures);
        CHECK(g2.cols == 3 && g2.rows == 2, failures);

        // Exact boundary points do not add an extra empty row or column
        GridBounds g3 = opts.ComputeGrid(10.0, 20.0, 16.0, 24.0, 2.0);
        CHECK(Near(g3.minX, 10.0) && Near(g3.maxX, 16.0), failures);
        CHECK(Near(g3.minY, 20.0) && Near(g3.maxY, 24.0), failures);
        CHECK(g3.cols == 3 && g3.rows == 2, failures);

        // Single-point degenerate box yields 1x1 cell
        GridBounds g4 = opts.ComputeGrid(10.0, 20.0, 10.0, 20.0, 2.0);
        CHECK(g4.cols == 1 && g4.rows == 1, failures);
        CHECK(Near(g4.minX, 10.0) && Near(g4.maxX, 12.0), failures);
        CHECK(Near(g4.minY, 20.0) && Near(g4.maxY, 22.0), failures);

        // Non-integer origin with negative coordinates
        opts.originX = 12.5;
        opts.originY = -37.25;
        GridBounds g5 = opts.ComputeGrid(13.1, -39.0, 18.0, -34.0, 3.0);
        // x: (13.1-12.5)/3 = 0.2 -> floor 0 (12.5); (18.0-12.5)/3 = 1.833 -> ceil 2 (18.5)
        // y: (-39.0-(-37.25))/3 = -0.583 -> floor -1 (-40.25); (-34.0-(-37.25))/3 = 1.083 -> ceil 2 (-31.25)
        CHECK(Near(g5.minX, 12.5) && Near(g5.maxX, 18.5) && g5.cols == 2, failures);
        CHECK(Near(g5.minY, -40.25) && Near(g5.maxY, -31.25) && g5.rows == 3, failures);
    }

    // 4. ComputeGrid: /extent fixes upper-left corner and cell counts
    {
        GridOriginOptions opts;
        opts.hasExtent = true;
        opts.extentMinX = 100.25;
        opts.extentMinY = 200.5;
        opts.extentMaxX = 109.25;
        opts.extentMaxY = 206.5;
        GridBounds g = opts.ComputeGrid(0.0, 0.0, 1000.0, 1000.0, 3.0);
        CHECK(Near(g.minX, 100.25) && Near(g.maxY, 206.5), failures);
        CHECK(g.cols == 3 && g.rows == 2, failures);
        CHECK(Near(g.maxX, 109.25) && Near(g.minY, 200.5), failures);
    }

    // 5. PointToGridCell: interior, boundary, out-of-bounds negative offset, rounding tolerance
    {
        GridBounds g;
        g.minX = 100.0;
        g.minY = 200.0;
        g.maxX = 106.0;
        g.maxY = 204.0;
        g.cols = 3;
        g.rows = 2;
        const double cell = 2.0;
        int col = -99, row = -99;

        // Interior point
        CHECK(PointToGridCell(103.0, 201.0, g, cell, col, row) && col == 1 && row == 1, failures);

        // Exact corners
        CHECK(PointToGridCell(100.0, 204.0, g, cell, col, row) && col == 0 && row == 0, failures);
        CHECK(PointToGridCell(106.0, 200.0, g, cell, col, row) && col == 2 && row == 1, failures);

        // Points outside by -0.3 cell must be rejected, not truncated to col 0 / row 0
        CHECK(!PointToGridCell(99.4, 202.0, g, cell, col, row), failures);
        CHECK(!PointToGridCell(102.0, 204.6, g, cell, col, row), failures);
        CHECK(!PointToGridCell(106.6, 202.0, g, cell, col, row), failures);
        CHECK(!PointToGridCell(102.0, 199.4, g, cell, col, row), failures);

        // Tiny floating-point drift (1e-12) snaps cleanly to edge cell
        CHECK(PointToGridCell(100.0 - 1e-12, 204.0 + 1e-12, g, cell, col, row) && col == 0 && row == 0, failures);
        CHECK(PointToGridCell(106.0 + 1e-12, 200.0 - 1e-12, g, cell, col, row) && col == 2 && row == 1, failures);
    }

    if (failures == 0) std::cout << "  all passed\n";
    return failures;
}
