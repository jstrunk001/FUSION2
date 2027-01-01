#include"test_pch.hpp"
#include"TestUtils.hpp"
#include"..\run\FusionPointStats.hpp"
#include"..\run\PointMetricCalculator.hpp"
#include<random>

// Unit tests of the FUSION2 gridmetrics statistics ported into Lazuli
// (FusionPointStats) and of the per-cell bookkeeping (PointMetricCalculator).
// Expected values were computed independently in R (sd(), quantile(type = 7),
// and the textbook L-moment and moment formulas with an n - 1 divisor).

namespace lazuli {

	namespace {

		// The value of one named band, looked up by its name
		float bandValue(const std::vector<float>& values, const std::vector<std::string>& names, const std::string& name) {
			auto it = std::find(names.begin(), names.end(), name);
			if (it == names.end()) {
				ADD_FAILURE() << "No band named " << name;
				return std::numeric_limits<float>::quiet_NaN();
			}
			return values[it - names.begin()];
		}

		// A relative tolerance for float results computed in double precision
		void expectClose(float actual, double expected, const std::string& what) {
			double tolerance = 1e-5 * std::max(1.0, std::abs(expected));
			EXPECT_NEAR(actual, expected, tolerance) << what;
		}

		// One return with a height, an intensity, and a return number
		LasPoint makeReturn(double height, int intensity, uint8_t returnNumber) {
			return LasPoint(0., 0., height, intensity, returnNumber);
		}

		// The settings used by most calculator tests: canopy cutoff 2, exact
		// heights, strata breaks 0.5, 2, 5, a 2 x 2 cell, every group on
		PointMetricCalculator::Settings defaultSettings() {
			PointMetricCalculator::Settings settings;
			settings.canopyCutoff = 2.;
			settings.roundingMultiplier = 0;
			settings.strataBreaks = { 0.5, 2., 5. };
			settings.cellArea = 4.;
			settings.doHtGroup = true;
			settings.doCoverGroup = true;
			settings.doIntensityGroup = true;
			settings.doStrataGroup = true;
			return settings;
		}

		// Five returns: two below the canopy cutoff, three above, one with
		// return number 0 (counted as r9count, as in FUSION2)
		std::vector<LasPoint> fiveReturns() {
			return {
				makeReturn(0.1, 10, 1)
				, makeReturn(1.0, 20, 2)
				, makeReturn(3.0, 30, 1)
				, makeReturn(4.0, 40, 1)
				, makeReturn(6.0, 50, 0)
			};
		}
	}

	TEST(FusionPointStatsTest, fourValues) {
		std::vector<float> values = { 4.f, 2.f, 1.f, 3.f };
		fusionstats::PointStatBundle bundle = fusionstats::computePointStatBundle(values);

		expectClose(bundle.min, 1., "min");
		expectClose(bundle.max, 4., "max");
		expectClose(bundle.mean, 2.5, "mean");
		expectClose(bundle.stddev, 1.2909944, "stddev");
		expectClose(bundle.variance, 1.6666667, "variance");
		expectClose(bundle.skewness, 0., "skewness");
		expectClose(bundle.kurtosis, 1.23, "kurtosis");
		expectClose(bundle.crr, 0.5, "crr");
		expectClose(bundle.mode, 1.25, "mode: tied bins, the lowest wins");
		expectClose(bundle.p10, 1.3, "p10");
		expectClose(bundle.p95, 3.85, "p95");
		expectClose(bundle.iqr, 1.5, "iqr");
		expectClose(bundle.aad, 1., "aad");
		expectClose(bundle.madMedian, 1., "mad_median");
		expectClose(bundle.l1, 2.5, "l1");
		expectClose(bundle.l2, 0.8333333, "l2");
		expectClose(bundle.l3, 0., "l3");
		expectClose(bundle.l4, 0., "l4");
		expectClose(bundle.lCV, 0.3333333, "l_cv");
		expectClose(bundle.quadraticMean, 2.7386128, "quadratic_mean");
		expectClose(bundle.cubicMean, 2.9240177, "cubic_mean");
		expectClose(fusionstats::computeProfileArea(bundle), 1.47, "profile_area");
	}

	TEST(FusionPointStatsTest, tenValuesWithTies) {
		std::vector<float> values = { 7.15f, 0.3f, 2.2f, 18.0f, 1.7f, 2.2f, 5.9f, 12.6f, 2.4f, 7.1f };
		fusionstats::PointStatBundle bundle = fusionstats::computePointStatBundle(values);

		expectClose(bundle.mean, 5.955, "mean");
		expectClose(bundle.stddev, 5.6065661, "stddev");
		expectClose(bundle.variance, 31.4335833, "variance");
		expectClose(bundle.skewness, 1.0311009, "skewness");
		expectClose(bundle.kurtosis, 2.8012066, "kurtosis");
		expectClose(bundle.crr, 0.3194915, "crr");
		expectClose(bundle.mode, 2.25, "mode: three values in the 2.0-2.5 bin");
		expectClose(bundle.p10, 1.56, "p10");
		expectClose(bundle.p95, 15.57, "p95");
		expectClose(bundle.iqr, 4.9375, "iqr");
		expectClose(bundle.aad, 4.206, "aad");
		expectClose(bundle.madMedian, 4.195, "mad_median");
		expectClose(bundle.l2, 3.095, "l2");
		expectClose(bundle.l3, 1.1325, "l3");
		expectClose(bundle.l4, 0.5325, "l4");
		expectClose(bundle.lCV, 0.5197313, "l_cv");
		expectClose(bundle.lSkewness, 0.3659128, "l_skewness");
		expectClose(bundle.lKurtosis, 0.1720517, "l_kurtosis");
		expectClose(bundle.quadraticMean, 7.9845006, "quadratic_mean");
		expectClose(bundle.cubicMean, 9.5832941, "cubic_mean");
		expectClose(fusionstats::computeProfileArea(bundle), 5.1358, "profile_area");
	}

	TEST(FusionPointStatsTest, oneAndTwoValues) {

		// 1. one value: no spread, every percentile is the value
		fusionstats::PointStatBundle one = fusionstats::computePointStatBundle({ 3.f });
		expectClose(one.mean, 3., "one value: mean");
		expectClose(one.stddev, 0., "one value: stddev");
		expectClose(one.variance, 0., "one value: variance");
		expectClose(one.skewness, 0., "one value: skewness");
		expectClose(one.kurtosis, 0., "one value: kurtosis");
		expectClose(one.crr, 0., "one value: crr");
		expectClose(one.p01, 3., "one value: p01");
		expectClose(one.p99, 3., "one value: p99");
		expectClose(one.l2, 0., "one value: l2");
		expectClose(one.mode, 3.25, "one value: mode");

		// 2. two values: the n - 1 divisor gives variance 2 for 1 and 3
		fusionstats::PointStatBundle two = fusionstats::computePointStatBundle({ 3.f, 1.f });
		expectClose(two.mean, 2., "two values: mean");
		expectClose(two.variance, 2., "two values: variance");
		expectClose(two.stddev, std::sqrt(2.), "two values: stddev");
		expectClose(two.p50, 2., "two values: p50");
		expectClose(two.l2, 1., "two values: l2 is half the gap between them");
		expectClose(two.l3, 0., "two values: l3 needs three values");
	}

	TEST(FusionPointStatsTest, roundHeightSteps) {

		// 1. meters: 2 cm steps, each height moved to the middle of its step
		expectClose(fusionstats::roundHeight(0.5, fusionstats::roundingMultiplierMeters), 0.51, "0.5 m");
		expectClose(fusionstats::roundHeight(0.49, fusionstats::roundingMultiplierMeters), 0.49, "0.49 m");
		expectClose(fusionstats::roundHeight(2.0, fusionstats::roundingMultiplierMeters), 2.01, "2.0 m");

		// 2. feet: 1/16 ft steps on either side of the 0.5 ft mode bin edge
		expectClose(fusionstats::roundHeight(0.5, fusionstats::roundingMultiplierFeet), 0.53125, "0.5 ft");
		expectClose(fusionstats::roundHeight(0.4999, fusionstats::roundingMultiplierFeet), 0.46875, "0.4999 ft");

		// 3. multiplier 0: rounding off
		expectClose(fusionstats::roundHeight(1.234, 0), 1.234, "exact");

		// 4. no rounded height moves across a 0.5-unit mode bin edge
		for (double height = -3.; height < 3.; height += 0.001) {
			for (int multiplier : { fusionstats::roundingMultiplierMeters, fusionstats::roundingMultiplierFeet }) {
				float heightFloat = (float)height;
				float rounded = fusionstats::roundHeight(height, multiplier);
				EXPECT_EQ(std::floor(heightFloat / 0.5f), std::floor(rounded / 0.5f)) << height << " x " << multiplier;
				EXPECT_LE(std::abs(rounded - heightFloat), 0.5 / multiplier + 1e-6) << height << " x " << multiplier;
			}
		}
	}

	TEST(FusionPointStatsTest, sortRoundedHeightsMatchesStdSort) {
		std::mt19937 generator(42);
		std::uniform_real_distribution<double> heightDistribution(-2., 60.);

		// 1. small, large, and sparse sets of heights in both unit systems
		for (int multiplier : { fusionstats::roundingMultiplierMeters, fusionstats::roundingMultiplierFeet }) {
			for (size_t count : { (size_t)1, (size_t)2, (size_t)5, (size_t)1000, (size_t)20000 }) {
				std::vector<float> heights;
				for (size_t i = 0; i < count; ++i) {
					heights.push_back(fusionstats::roundHeight(heightDistribution(generator), multiplier));
				}
				std::vector<float> expected = heights;
				std::sort(expected.begin(), expected.end());
				fusionstats::sortRoundedHeights(heights, multiplier);
				EXPECT_EQ(heights, expected) << count << " heights x " << multiplier;
			}
		}
	}

	TEST(FusionPointStatsTest, stratumIndexAtBreaks) {
		std::vector<double> breaks = { 0.5, 2., 5. };
		EXPECT_EQ(fusionstats::assignStratumIndex(-1., breaks), (size_t)0);
		EXPECT_EQ(fusionstats::assignStratumIndex(0.49, breaks), (size_t)0);
		EXPECT_EQ(fusionstats::assignStratumIndex(0.5, breaks), (size_t)1);
		EXPECT_EQ(fusionstats::assignStratumIndex(2., breaks), (size_t)2);
		EXPECT_EQ(fusionstats::assignStratumIndex(4.99, breaks), (size_t)2);
		EXPECT_EQ(fusionstats::assignStratumIndex(5., breaks), (size_t)3);
		EXPECT_EQ(fusionstats::assignStratumIndex(100., breaks), (size_t)3);
	}

	TEST(FusionPointStatsTest, runningStatsMergeMatchesOnePass) {
		std::vector<float> values = { 0.3f, 1.7f, 2.2f, 2.2f, 2.4f, 5.9f, 7.1f, 7.15f, 12.6f, 18.f };

		// 1. all values in one pass
		RunningStats onePass;
		for (float value : values) {
			onePass.add(value);
		}

		// 2. the same values split in three parts, one of them empty, then merged
		RunningStats firstPart, secondPart, emptyPart;
		for (size_t i = 0; i < values.size(); ++i) {
			if (i < 3) {
				firstPart.add(values[i]);
			}
			else {
				secondPart.add(values[i]);
			}
		}
		RunningStats merged;
		merged.merge(emptyPart);
		merged.merge(firstPart);
		merged.merge(secondPart);
		merged.merge(emptyPart);

		EXPECT_EQ(merged.count, onePass.count);
		expectClose((float)merged.reportedMean(), 5.955, "merged mean");
		expectClose((float)merged.sampleVariance(), 31.4335833, "merged variance");
		expectClose((float)onePass.sampleVariance(), 31.4335833, "one-pass variance");
		EXPECT_EQ(merged.min, 0.3f);
		EXPECT_EQ(merged.max, 18.f);
	}

	TEST(PointMetricCalculatorTest, bandCountsAndNames) {
		PointMetricCalculator::setInfo(defaultSettings());
		EXPECT_EQ(PointMetricCalculator::htBandNames().size(), PointMetricCalculator::htBandCount);
		EXPECT_EQ(PointMetricCalculator::intensityBandNames().size(), PointMetricCalculator::intensityBandCount);
		EXPECT_EQ(PointMetricCalculator::coverBandNames().size(), (size_t)17);

		// 4 strata x 7 bands, plus 4 intensity strata x 6 bands
		std::vector<std::string> strataNames = PointMetricCalculator::strataBandNames();
		EXPECT_EQ(strataNames.size(), (size_t)(4 * 7 + 4 * 6));
		EXPECT_EQ(strataNames.front(), "density_stratum_00");
		EXPECT_EQ(strataNames.back(), "intstratum_03_max");
	}

	TEST(PointMetricCalculatorTest, fiveReturnCell) {
		PointMetricCalculator::setInfo(defaultSettings());
		PointMetricCalculator cell;
		for (const LasPoint& point : fiveReturns()) {
			cell.addPoint(point);
		}
		ASSERT_TRUE(cell.hasPoints());
		PointMetricCalculator::Results results;
		cell.computeResults(results);

		std::vector<std::string> htNames = PointMetricCalculator::htBandNames();
		std::vector<std::string> coverNames = PointMetricCalculator::coverBandNames();
		std::vector<std::string> intNames = PointMetricCalculator::intensityBandNames();
		std::vector<std::string> strataNames = PointMetricCalculator::strataBandNames();
		ASSERT_EQ(results.ht.size(), htNames.size());
		ASSERT_EQ(results.cover.size(), coverNames.size());
		ASSERT_EQ(results.intensity.size(), intNames.size());
		ASSERT_EQ(results.strata.size(), strataNames.size());

		// 1. heights of the three canopy returns: 3, 4, 6
		expectClose(bandValue(results.ht, htNames, "ht_mean"), 4.3333333, "ht_mean");
		expectClose(bandValue(results.ht, htNames, "ht_stddev"), 1.5275252, "ht_stddev");
		expectClose(bandValue(results.ht, htNames, "ht_min"), 3., "ht_min");
		expectClose(bandValue(results.ht, htNames, "ht_mode"), 3.25, "ht_mode");

		// 2. cover and counts
		expectClose(bandValue(results.cover, coverNames, "canopy_cover"), 60., "canopy_cover");
		expectClose(bandValue(results.cover, coverNames, "point_density"), 1.25, "point_density");
		expectClose(bandValue(results.cover, coverNames, "r1count"), 3., "r1count");
		expectClose(bandValue(results.cover, coverNames, "r2count"), 1., "r2count");
		expectClose(bandValue(results.cover, coverNames, "r3count"), 0., "r3count");
		expectClose(bandValue(results.cover, coverNames, "r9count"), 1., "r9count holds return number 0");
		expectClose(bandValue(results.cover, coverNames, "allcover"), 60., "allcover");
		expectClose(bandValue(results.cover, coverNames, "afcover"), 100., "afcover");
		expectClose(bandValue(results.cover, coverNames, "allabovemean"), 20., "allabovemean");
		expectClose(bandValue(results.cover, coverNames, "allabovemode"), 40., "allabovemode");
		expectClose(bandValue(results.cover, coverNames, "afabovemean"), 33.333333, "afabovemean");
		expectClose(bandValue(results.cover, coverNames, "afabovemode"), 66.666667, "afabovemode");

		// 3. intensities of the canopy returns: 30, 40, 50
		expectClose(bandValue(results.intensity, intNames, "int_mean"), 40., "int_mean");
		expectClose(bandValue(results.intensity, intNames, "int_stddev"), 10., "int_stddev");

		// 4. strata, which count every return
		expectClose(bandValue(results.strata, strataNames, "density_stratum_02"), 0.5, "density_stratum_02");
		expectClose(bandValue(results.strata, strataNames, "stratum_02_count"), 2., "stratum_02_count");
		expectClose(bandValue(results.strata, strataNames, "stratum_02_proportion"), 0.4, "stratum_02_proportion");
		expectClose(bandValue(results.strata, strataNames, "stratum_02_mean"), 3.5, "stratum_02_mean");
		expectClose(bandValue(results.strata, strataNames, "stratum_02_stddev"), 0.70710678, "stratum_02_stddev");
		expectClose(bandValue(results.strata, strataNames, "stratum_02_min"), 3., "stratum_02_min");
		expectClose(bandValue(results.strata, strataNames, "stratum_02_max"), 4., "stratum_02_max");
		expectClose(bandValue(results.strata, strataNames, "stratum_00_stddev"), 0., "one value in a stratum");
		expectClose(bandValue(results.strata, strataNames, "intstratum_02_mean"), 35., "intstratum_02_mean");
		expectClose(bandValue(results.strata, strataNames, "intstratum_03_count"), 1., "intstratum_03_count");
	}

	TEST(PointMetricCalculatorTest, roundedHeights) {
		PointMetricCalculator::Settings settings = defaultSettings();
		settings.roundingMultiplier = fusionstats::roundingMultiplierMeters;
		PointMetricCalculator::setInfo(settings);

		// 1. canopy heights 2.0, 3.0, 5.0 are stored as 2.01, 3.01, 5.01
		PointMetricCalculator cell;
		cell.addPoint(makeReturn(2.0, 1, 1));
		cell.addPoint(makeReturn(3.0, 1, 1));
		cell.addPoint(makeReturn(5.0, 1, 1));
		PointMetricCalculator::Results results;
		cell.computeResults(results);
		std::vector<std::string> htNames = PointMetricCalculator::htBandNames();
		std::vector<std::string> strataNames = PointMetricCalculator::strataBandNames();
		expectClose(bandValue(results.ht, htNames, "ht_mean"), 3.3433333, "rounded ht_mean");
		expectClose(bandValue(results.ht, htNames, "ht_stddev"), 1.5275252, "rounded ht_stddev");

		// 2. strata use the unrounded heights
		expectClose(bandValue(results.strata, strataNames, "stratum_02_mean"), 2.5, "unrounded stratum_02_mean");
		expectClose(bandValue(results.strata, strataNames, "stratum_03_mean"), 5., "unrounded stratum_03_mean");
	}

	TEST(PointMetricCalculatorTest, cellWithoutCanopyReturnsOrFirstReturns) {
		PointMetricCalculator::setInfo(defaultSettings());

		// 1. returns below the canopy cutoff only: ht_ and int_ get the no-height value
		PointMetricCalculator lowCell;
		lowCell.addPoint(makeReturn(1.0, 20, 1));
		PointMetricCalculator::Results lowResults;
		lowCell.computeResults(lowResults);
		for (float value : lowResults.ht) {
			EXPECT_EQ(value, PointMetricCalculator::noHeightValue);
		}
		for (float value : lowResults.intensity) {
			EXPECT_EQ(value, PointMetricCalculator::noHeightValue);
		}
		std::vector<std::string> coverNames = PointMetricCalculator::coverBandNames();
		expectClose(bandValue(lowResults.cover, coverNames, "canopy_cover"), 0., "no canopy: canopy_cover");
		expectClose(bandValue(lowResults.cover, coverNames, "afcover"), 0., "no canopy: afcover");

		// 2. no first returns: the first-return cover bands have no value
		PointMetricCalculator noFirstCell;
		noFirstCell.addPoint(makeReturn(3.0, 20, 2));
		PointMetricCalculator::Results noFirstResults;
		noFirstCell.computeResults(noFirstResults);
		EXPECT_TRUE(std::isnan(bandValue(noFirstResults.cover, coverNames, "afcover")));
		EXPECT_TRUE(std::isnan(bandValue(noFirstResults.cover, coverNames, "afabovemean")));
		EXPECT_TRUE(std::isnan(bandValue(noFirstResults.cover, coverNames, "afabovemode")));
		expectClose(bandValue(noFirstResults.cover, coverNames, "allcover"), 100., "no first returns: allcover");
	}

	TEST(PointMetricCalculatorTest, emptyStratum) {
		PointMetricCalculator::Settings settings = defaultSettings();
		settings.strataBreaks = { 0.5, 2., 5., 10. };
		PointMetricCalculator::setInfo(settings);
		PointMetricCalculator cell;
		for (const LasPoint& point : fiveReturns()) {
			cell.addPoint(point);
		}
		PointMetricCalculator::Results results;
		cell.computeResults(results);
		std::vector<std::string> strataNames = PointMetricCalculator::strataBandNames();

		// 1. nothing at or above 10: count, proportion, and density 0, statistics the no-height value
		expectClose(bandValue(results.strata, strataNames, "density_stratum_04"), 0., "empty density");
		expectClose(bandValue(results.strata, strataNames, "stratum_04_count"), 0., "empty count");
		expectClose(bandValue(results.strata, strataNames, "stratum_04_proportion"), 0., "empty proportion");
		for (const std::string& stat : { "mean", "stddev", "min", "max" }) {
			EXPECT_EQ(bandValue(results.strata, strataNames, "stratum_04_" + stat), PointMetricCalculator::noHeightValue) << stat;
			EXPECT_EQ(bandValue(results.strata, strataNames, "intstratum_04_" + stat), PointMetricCalculator::noHeightValue) << stat;
		}
	}

	TEST(PointMetricCalculatorTest, mergeAcrossFilesMatchesOneCell) {
		PointMetricCalculator::setInfo(defaultSettings());
		std::vector<LasPoint> points = fiveReturns();

		// 1. all returns in one cell
		PointMetricCalculator oneCell;
		for (const LasPoint& point : points) {
			oneCell.addPoint(point);
		}
		PointMetricCalculator::Results oneResults;
		oneCell.computeResults(oneResults);

		// 2. the returns read from two files, plus a file with no returns in the cell, merged
		PointMetricCalculator firstFile, secondFile, emptyFile, mergedCell;
		for (size_t i = 0; i < points.size(); ++i) {
			if (i % 2 == 0) {
				firstFile.addPoint(points[i]);
			}
			else {
				secondFile.addPoint(points[i]);
			}
		}
		mergedCell.merge(emptyFile);
		mergedCell.merge(secondFile);
		mergedCell.merge(firstFile);
		EXPECT_FALSE(firstFile.hasPoints());
		EXPECT_FALSE(secondFile.hasPoints());
		PointMetricCalculator::Results mergedResults;
		mergedCell.computeResults(mergedResults);

		// 3. every band agrees
		ASSERT_EQ(mergedResults.ht.size(), oneResults.ht.size());
		ASSERT_EQ(mergedResults.strata.size(), oneResults.strata.size());
		for (size_t i = 0; i < oneResults.ht.size(); ++i) {
			EXPECT_FLOAT_EQ(mergedResults.ht[i], oneResults.ht[i]) << "ht band " << i;
		}
		for (size_t i = 0; i < oneResults.cover.size(); ++i) {
			EXPECT_FLOAT_EQ(mergedResults.cover[i], oneResults.cover[i]) << "cover band " << i;
		}
		for (size_t i = 0; i < oneResults.intensity.size(); ++i) {
			EXPECT_FLOAT_EQ(mergedResults.intensity[i], oneResults.intensity[i]) << "int band " << i;
		}
		for (size_t i = 0; i < oneResults.strata.size(); ++i) {
			EXPECT_NEAR(mergedResults.strata[i], oneResults.strata[i], 1e-5) << "strata band " << i;
		}
	}
}
