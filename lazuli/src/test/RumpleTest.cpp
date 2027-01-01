#include"test_pch.hpp"
#include"..\gis\src\RasterAlgos.hpp"

namespace lazuli {

	namespace {
		// The rumple of a 10 by 10 cell surface whose heights come from a function of x and y
		template<class HEIGHTFUNC>
		double rumpleOf(coord_t cellSize, const HEIGHTFUNC& height) {
			Raster<double> surface{ Alignment(Extent(0, 10 * cellSize, 0, 10 * cellSize), 10, 10) };
			for (cell_t cell = 0; cell < surface.ncell(); ++cell) {
				surface[cell].has_value() = true;
				surface[cell].value() = height(surface.xFromCell(cell), surface.yFromCell(cell));
			}
			auto result = viewRumple<double, double>(CropView<double>(&surface, surface, SnapType::near));
			EXPECT_TRUE(result.has_value());
			return result.value();
		}
	}

	TEST(RumpleTest, LevelSurfaceIsOne) {
		for (coord_t cellSize : { 0.5, 1., 2., 3. }) {
			EXPECT_DOUBLE_EQ(rumpleOf(cellSize, [](coord_t x, coord_t y) { return 20.; }), 1.) << "cell size " << cellSize;
		}
	}

	TEST(RumpleTest, TiltedPlaneIsOneOverCosineOfSlope) {
		for (coord_t cellSize : { 1., 3. }) {
			for (double slopeDegrees : { 10., 45., 70. }) {
				const double slope = slopeDegrees / 180. * M_PI;
				const double expected = 1. / std::cos(slope);

				// tilted along the x axis
				EXPECT_NEAR(rumpleOf(cellSize, [&](coord_t x, coord_t y) { return std::tan(slope) * x; }), expected, 1e-9)
					<< "cell size " << cellSize << ", slope " << slopeDegrees;

				// tilted along the diagonal
				EXPECT_NEAR(rumpleOf(cellSize, [&](coord_t x, coord_t y) { return std::tan(slope) * (x + y) / std::sqrt(2.); }), expected, 1e-9)
					<< "cell size " << cellSize << ", slope " << slopeDegrees;
			}
		}
	}
}
