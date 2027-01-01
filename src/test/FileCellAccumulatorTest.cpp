#include"test_pch.hpp"
#include"..\run\FileCellAccumulator.hpp"
#include<numeric>
#include<random>

// FileCellAccumulator must give exactly the results of adding the same returns
// one at a time to a PointMetricCalculator per cell.

namespace lazuli {

	namespace {

		struct CellReturn {
			size_t cell;
			LasPoint point;
		};

		PointMetricCalculator::Settings allGroups(int roundingMultiplier) {
			PointMetricCalculator::Settings settings;
			settings.canopyCutoff = 2.;
			settings.roundingMultiplier = roundingMultiplier;
			settings.strataBreaks = { 0.5, 2., 5., 10. };
			settings.cellArea = 400.;
			settings.doHtGroup = true;
			settings.doCoverGroup = true;
			settings.doIntensityGroup = true;
			settings.doStrataGroup = true;
			return settings;
		}

		// Random returns over nCells cells. Cell 0 gets no returns and cell 1
		// only returns below the canopy cutoff.
		std::vector<CellReturn> randomReturns(size_t nReturns, size_t nCells, unsigned int seed) {
			std::mt19937 random(seed);
			std::uniform_int_distribution<size_t> cells(1, nCells - 1);
			std::uniform_real_distribution<double> heights(-1., 40.);
			std::uniform_int_distribution<int> intensities(0, 65535);
			std::uniform_int_distribution<int> returnNumbers(0, 10);
			std::vector<CellReturn> returns;
			for (size_t i = 0; i < nReturns; ++i) {
				size_t cell = cells(random);
				double height = (cell == 1) ? 1. : heights(random);
				returns.push_back({ cell, LasPoint(0., 0., height, intensities(random), (uint8_t)returnNumbers(random)) });
			}
			return returns;
		}

		void expectSame(const std::vector<float>& actual, const std::vector<float>& expected, const std::string& what) {
			ASSERT_EQ(actual.size(), expected.size()) << what;
			for (size_t i = 0; i < actual.size(); ++i) {
				if (std::isnan(expected[i])) {
					EXPECT_TRUE(std::isnan(actual[i])) << what << " band " << i;
				}
				else {
					EXPECT_EQ(actual[i], expected[i]) << what << " band " << i;
				}
			}
		}

		void expectSame(const PointMetricCalculator::Results& actual, const PointMetricCalculator::Results& expected, size_t cell) {
			std::string label = "cell " + std::to_string(cell);
			expectSame(actual.ht, expected.ht, label + " heights");
			expectSame(actual.cover, expected.cover, label + " cover");
			expectSame(actual.intensity, expected.intensity, label + " intensity");
			expectSame(actual.strata, expected.strata, label + " strata");
		}

		// Checks all three ways of reading a cell against the simple calculator
		void compareWithSimpleCalculator(const PointMetricCalculator::Settings& settings, size_t nReturns, size_t batchSize, size_t expectedBatches) {
			PointMetricCalculator::setInfo(settings);
			const size_t nCells = 50;
			std::vector<PointMetricCalculator> simple(nCells);
			FileCellAccumulator file(nCells, batchSize);
			for (const CellReturn& r : randomReturns(nReturns, nCells, 7)) {
				simple[r.cell].addPoint(r.point);
				file.addPoint(r.cell, r.point);
			}
			file.finishAdding();
			if (expectedBatches > 0) {
				EXPECT_EQ(file.nBatches(), expectedBatches);
			}

			std::vector<PointMetricCalculator::Results> expected(nCells);
			std::vector<size_t> cells;
			for (size_t cell = 0; cell < nCells; ++cell) {
				cells.push_back(cell);
				ASSERT_EQ(file.hasPoints(cell), simple[cell].hasPoints()) << cell;
				PointMetricCalculator extracted = file.extractCell(cell);
				ASSERT_EQ(extracted.hasPoints(), simple[cell].hasPoints()) << cell;
				if (!simple[cell].hasPoints()) {
					continue;
				}
				simple[cell].computeResults(expected[cell]);
				PointMetricCalculator::Results actual;
				file.computeResults(cell, actual);
				expectSame(actual, expected[cell], cell);
				extracted.computeResults(actual);
				expectSame(actual, expected[cell], cell);
			}
			std::vector<PointMetricCalculator> released = file.extractCellsAndRelease(cells);
			EXPECT_EQ(file.nBatches(), (size_t)0);
			for (size_t cell = 0; cell < nCells; ++cell) {
				ASSERT_EQ(released[cell].hasPoints(), simple[cell].hasPoints()) << cell;
				if (simple[cell].hasPoints()) {
					PointMetricCalculator::Results actual;
					released[cell].computeResults(actual);
					expectSame(actual, expected[cell], cell);
				}
			}
		}
	}

	TEST(FileCellAccumulatorTest, oneBatch) {
		compareWithSimpleCalculator(allGroups(0), 20000, 1000000, 1);
	}

	TEST(FileCellAccumulatorTest, manyBatches) {
		compareWithSimpleCalculator(allGroups(0), 20000, 137, 0);
	}

	TEST(FileCellAccumulatorTest, oneRecordPerBatch) {
		compareWithSimpleCalculator(allGroups(0), 500, 1, 0);
	}

	TEST(FileCellAccumulatorTest, roundedHeights) {
		compareWithSimpleCalculator(allGroups(fusionstats::roundingMultiplierMeters), 20000, 777, 0);
	}

	TEST(FileCellAccumulatorTest, noReturns) {
		compareWithSimpleCalculator(allGroups(0), 0, 100, 0);
	}

	TEST(FileCellAccumulatorTest, eachGroupAlone) {
		for (int group = 0; group < 4; ++group) {
			PointMetricCalculator::Settings settings = allGroups(0);
			settings.doHtGroup = group == 0;
			settings.doCoverGroup = group == 1;
			settings.doIntensityGroup = group == 2;
			settings.doStrataGroup = group == 3;
			compareWithSimpleCalculator(settings, 5000, 200, 0);
		}
	}

	// A batch that is exactly full when the file ends leaves nothing over
	TEST(FileCellAccumulatorTest, batchEndsAtItsLimit) {
		PointMetricCalculator::setInfo(allGroups(0));
		FileCellAccumulator file(2, 4);
		for (int i = 0; i < 8; ++i) {
			file.addPoint(1, LasPoint(0., 0., 3. + i, i, 1));
		}
		EXPECT_EQ(file.nBatches(), (size_t)2);
		file.finishAdding();
		EXPECT_EQ(file.nBatches(), (size_t)2);
		PointMetricCalculator::Results results;
		file.computeResults(1, results);
		EXPECT_EQ(results.ht[0], 3.f);
		EXPECT_EQ(results.ht[1], 10.f);
	}

	// A cell built from three files gives the bands of all its returns together.
	// Strata are left out: their running sums depend on the order of the files.
	TEST(FileCellAccumulatorTest, threeFiles) {
		PointMetricCalculator::Settings settings = allGroups(0);
		settings.doStrataGroup = false;
		PointMetricCalculator::setInfo(settings);
		const size_t nCells = 10;
		std::vector<PointMetricCalculator> simple(nCells);
		std::vector<PointMetricCalculator> shared(nCells);
		std::vector<size_t> cells(nCells);
		std::iota(cells.begin(), cells.end(), (size_t)0);
		for (unsigned int fileNumber = 0; fileNumber < 3; ++fileNumber) {
			FileCellAccumulator file(nCells, 100);
			for (const CellReturn& r : randomReturns(3000, nCells, fileNumber)) {
				simple[r.cell].addPoint(r.point);
				file.addPoint(r.cell, r.point);
			}
			file.finishAdding();
			std::vector<PointMetricCalculator> parts = file.extractCellsAndRelease(cells);
			for (size_t cell = 0; cell < nCells; ++cell) {
				shared[cell].merge(parts[cell]);
			}
		}
		EXPECT_FALSE(shared[0].hasPoints());
		for (size_t cell = 1; cell < nCells; ++cell) {
			PointMetricCalculator::Results expected, actual;
			simple[cell].computeResults(expected);
			shared[cell].computeResults(actual);
			expectSame(actual, expected, cell);
		}
	}
}
