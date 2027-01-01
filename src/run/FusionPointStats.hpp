#pragma once
#ifndef LP_FUSIONPOINTSTATS_H
#define LP_FUSIONPOINTSTATS_H

#include<cmath>
#include<cstdint>
#include<string>
#include<vector>

// The per-cell statistics of FUSION2 gridmetrics, ported so that Lazuli and
// FUSION2 compute every metric band with the same formulas.
//
// Source: FUSION2 master, commit 6b40f8a (version 0.0.6 plus the ht_ rename):
//   src/libfusion_core/PointCloudStats.cpp   -- the statistics
//   include/fusion/metrics/HeightRounding.h  -- height rounding
//   src/libfusion_core/HeightRounding.cpp    -- ordering rounded heights
// The formulas are copied line for line. A change to either program's
// formulas should be made in both, and the unit tests in
// src/test/FusionPointStatsTest.cpp updated to match.
namespace lazuli::fusionstats {

	// The 39 statistics FUSION2 reports for a set of values (heights or
	// intensities), in FUSION2's band order.
	struct PointStatBundle {
		float min = 0.f, max = 0.f, mean = 0.f, stddev = 0.f, variance = 0.f, cv = 0.f, skewness = 0.f, kurtosis = 0.f, crr = 0.f;
		float mode = 0.f, median = 0.f, iqr = 0.f;
		float p01 = 0.f, p05 = 0.f, p10 = 0.f, p20 = 0.f, p25 = 0.f, p30 = 0.f, p40 = 0.f, p50 = 0.f, p60 = 0.f, p70 = 0.f, p75 = 0.f, p80 = 0.f, p90 = 0.f, p95 = 0.f, p99 = 0.f;
		float aad = 0.f;                       // average absolute deviation about the mean
		float madMedian = 0.f, madMode = 0.f;  // average absolute deviation about the median and the mode
		float l1 = 0.f, l2 = 0.f, l3 = 0.f, l4 = 0.f, lCV = 0.f, lSkewness = 0.f, lKurtosis = 0.f;
		float quadraticMean = 0.f, cubicMean = 0.f;
	};

	// Computes the statistics of values already sorted in ascending order.
	// values must not be empty.
	PointStatBundle computePointStatBundleFromSorted(const std::vector<float>& values);

	// Sorts a copy of values, then computes the statistics. values must not be empty.
	PointStatBundle computePointStatBundle(std::vector<float> values);

	// The band names for a prefix ("ht_" or "int_"), in the same order as
	// pointStatBundleAsVector() returns the values.
	std::vector<std::string> pointStatBundleColumnNames(const std::string& prefix);
	std::vector<float> pointStatBundleAsVector(const PointStatBundle& b);

	// The area under the percentile curve (ht_profile_area): the trapezoid
	// rule over p01..p99 against percentile rank, measured above the minimum.
	float computeProfileArea(const PointStatBundle& bundle);

	// The index of the stratum a height falls in: the number of breaks the
	// height is at or above. Heights below the first break are stratum 0.
	size_t assignStratumIndex(double height, const std::vector<double>& breaks);

	// Height rounding: a height h becomes the middle of its step,
	// (floor(h * multiplier) + 0.5) / multiplier, with a multiplier of 50 for
	// meters (2 cm steps) or 16 for feet (1/16 ft steps). No height moves more
	// than 1 cm, and a step never straddles an edge of the 0.5-unit bins that
	// the mode uses, so the mode is the same as without rounding.
	constexpr int roundingMultiplierMeters = 50;
	constexpr int roundingMultiplierFeet = 16;

	// Rounds one height. A multiplier of 0 means rounding is off: the height
	// is returned as a float, unchanged. The step is found from the height as
	// a float, the same value the unrounded path stores, so both put a height
	// in the same mode bin.
	inline float roundHeight(double height, int multiplier) {
		float heightFloat = (float)height;
		if (multiplier == 0) {
			return heightFloat;
		}
		double stepNumber = std::floor((double)heightFloat * multiplier);
		return (float)((stepNumber + 0.5) / multiplier);
	}

	// Puts heights produced by roundHeight() in ascending order, in place, by
	// counting how many fall on each step. Falls back to sorting the step
	// numbers when the heights span many more steps than there are heights.
	// The result is the same as std::sort on the same values.
	void sortRoundedHeights(std::vector<float>& heights, int multiplier);
}

#endif
