#include"run_pch.hpp"
#include"FusionPointStats.hpp"
#include<algorithm>
#include<cmath>
#include<numeric>

// Ported from FUSION2 master, commit 6b40f8a. See FusionPointStats.hpp.
namespace lazuli::fusionstats {

	namespace {

		// The percentile of sorted data by linear interpolation between the
		// two nearest order statistics (R's type 7)
		float getPercentile(const std::vector<float>& sortedData, double p) {
			if (sortedData.empty()) {
				return -9999.0f;
			}
			if (sortedData.size() == 1) {
				return sortedData[0];
			}
			double idx = p * (sortedData.size() - 1);
			size_t i0 = (size_t)std::floor(idx);
			size_t i1 = std::min(i0 + 1, sortedData.size() - 1);
			double frac = idx - i0;
			return (float)((1.0 - frac) * sortedData[i0] + frac * sortedData[i1]);
		}

		// The middle of the most common bin of width binSize, for sorted data.
		// When several bins tie, the lowest one wins.
		float getMode(const std::vector<float>& sortedData, float binSize = 0.5f) {
			if (sortedData.empty()) {
				return -9999.0f;
			}

			int bestBin = (int)std::floor(sortedData[0] / binSize);
			int bestCount = 0;
			int currentBin = bestBin;
			int currentCount = 0;

			for (float v : sortedData) {
				int b = (int)std::floor(v / binSize);
				if (b == currentBin) {
					currentCount++;
				}
				else {
					currentBin = b;
					currentCount = 1;
				}
				if (currentCount > bestCount) {
					bestCount = currentCount;
					bestBin = currentBin;
				}
			}

			return (bestBin + 0.5f) * binSize;
		}

		// Sample L-moments (Hosking 1990) of sorted data, from the
		// probability-weighted moments b0..b3. An L-moment that needs more
		// values than the data hold (l2 needs 2, l3 needs 3, l4 needs 4) stays 0.
		struct LMoments {
			double l1 = 0.0, l2 = 0.0, l3 = 0.0, l4 = 0.0;
		};

		LMoments computeLMoments(const std::vector<float>& sortedData) {
			LMoments result;
			const size_t n = sortedData.size();
			if (n == 0) {
				return result;
			}

			double b0 = 0.0, b1 = 0.0, b2 = 0.0, b3 = 0.0;
			for (size_t idx = 0; idx < n; ++idx) {
				double i = (double)(idx + 1); // 1-based rank of this order statistic
				double x = sortedData[idx];
				b0 += x;
				if (n >= 2) {
					b1 += x * (i - 1.0) / ((double)n - 1.0);
				}
				if (n >= 3) {
					b2 += x * (i - 1.0) * (i - 2.0) / (((double)n - 1.0) * ((double)n - 2.0));
				}
				if (n >= 4) {
					b3 += x * (i - 1.0) * (i - 2.0) * (i - 3.0) / (((double)n - 1.0) * ((double)n - 2.0) * ((double)n - 3.0));
				}
			}
			b0 /= n;
			b1 /= n;
			b2 /= n;
			b3 /= n;

			result.l1 = b0;
			if (n >= 2) {
				result.l2 = 2.0 * b1 - b0;
			}
			if (n >= 3) {
				result.l3 = 6.0 * b2 - 6.0 * b1 + b0;
			}
			if (n >= 4) {
				result.l4 = 20.0 * b3 - 30.0 * b2 + 12.0 * b1 - b0;
			}
			return result;
		}
	}

	PointStatBundle computePointStatBundle(std::vector<float> values) {
		std::sort(values.begin(), values.end());
		return computePointStatBundleFromSorted(values);
	}

	PointStatBundle computePointStatBundleFromSorted(const std::vector<float>& values) {
		PointStatBundle b;

		// 1. minimum, maximum, and mean
		const size_t n = values.size();
		double minV = values.front();
		double maxV = values.back();
		double sum = std::accumulate(values.begin(), values.end(), 0.0);
		double mean = sum / n;

		// 2. sums of powers of the deviations from the mean, and of the values
		double sqSum = 0.0, cubeSum = 0.0, quadSum = 0.0, absSum = 0.0, sqValSum = 0.0, cubeValSum = 0.0;
		for (float v : values) {
			double diff = v - mean;
			sqSum += diff * diff;
			cubeSum += diff * diff * diff;
			quadSum += diff * diff * diff * diff;
			absSum += std::abs(diff);
			sqValSum += (double)v * v;
			cubeValSum += (double)v * v * v;
		}

		// 3. moment statistics with an n - 1 divisor, as in FUSION 4.40: the
		//    standard deviation is the square root of the variance, and skewness
		//    and kurtosis divide their sums of cubed and fourth-power deviations
		//    by (n - 1) times that standard deviation cubed or to the fourth
		//    power. One value has no spread, so all four are 0.
		double var = (n > 1) ? (sqSum / (n - 1)) : 0.0;
		double stdDev = std::sqrt(var);
		double cv = (mean != 0.0) ? (stdDev / mean) : 0.0;
		double skew = (stdDev > 0.0) ? (cubeSum / ((n - 1) * std::pow(stdDev, 3.0))) : 0.0;
		double kurt = (stdDev > 0.0) ? (quadSum / ((n - 1) * std::pow(stdDev, 4.0))) : 0.0;
		double crr = (maxV > minV) ? ((mean - minV) / (maxV - minV)) : 0.0;

		b.min = (float)minV;
		b.max = (float)maxV;
		b.mean = (float)mean;
		b.stddev = (float)stdDev;
		b.variance = (float)var;
		b.cv = (float)cv;
		b.skewness = (float)skew;
		b.kurtosis = (float)kurt;
		b.crr = (float)crr;

		// 4. mode, median, interquartile range, and percentiles
		b.mode = getMode(values);
		b.median = getPercentile(values, 0.50);
		b.iqr = getPercentile(values, 0.75) - getPercentile(values, 0.25);

		b.p01 = getPercentile(values, 0.01);
		b.p05 = getPercentile(values, 0.05);
		b.p10 = getPercentile(values, 0.10);
		b.p20 = getPercentile(values, 0.20);
		b.p25 = getPercentile(values, 0.25);
		b.p30 = getPercentile(values, 0.30);
		b.p40 = getPercentile(values, 0.40);
		b.p50 = getPercentile(values, 0.50);
		b.p60 = getPercentile(values, 0.60);
		b.p70 = getPercentile(values, 0.70);
		b.p75 = getPercentile(values, 0.75);
		b.p80 = getPercentile(values, 0.80);
		b.p90 = getPercentile(values, 0.90);
		b.p95 = getPercentile(values, 0.95);
		b.p99 = getPercentile(values, 0.99);

		// 5. average absolute deviations about the mean, the median, and the mode
		b.aad = (float)(absSum / n);

		double madMedianSum = 0.0, madModeSum = 0.0;
		for (float v : values) {
			madMedianSum += std::abs(v - b.median);
			madModeSum += std::abs(v - b.mode);
		}
		b.madMedian = (float)(madMedianSum / n);
		b.madMode = (float)(madModeSum / n);

		// 6. L-moments and their ratios
		LMoments lm = computeLMoments(values);
		b.l1 = (float)lm.l1;
		b.l2 = (float)lm.l2;
		b.l3 = (float)lm.l3;
		b.l4 = (float)lm.l4;
		b.lCV = (lm.l1 != 0.0) ? (float)(lm.l2 / lm.l1) : 0.0f;
		b.lSkewness = (lm.l2 != 0.0) ? (float)(lm.l3 / lm.l2) : 0.0f;
		b.lKurtosis = (lm.l2 != 0.0) ? (float)(lm.l4 / lm.l2) : 0.0f;

		// 7. quadratic and cubic means
		b.quadraticMean = (float)std::sqrt(sqValSum / n);
		b.cubicMean = (float)std::cbrt(cubeValSum / n);

		return b;
	}

	std::vector<std::string> pointStatBundleColumnNames(const std::string& prefix) {
		return {
			prefix + "min", prefix + "max", prefix + "mean", prefix + "stddev", prefix + "variance",
			prefix + "cv", prefix + "skewness", prefix + "kurtosis", prefix + "crr",
			prefix + "mode", prefix + "median", prefix + "iqr",
			prefix + "p01", prefix + "p05", prefix + "p10", prefix + "p20", prefix + "p25",
			prefix + "p30", prefix + "p40", prefix + "p50", prefix + "p60", prefix + "p70",
			prefix + "p75", prefix + "p80", prefix + "p90", prefix + "p95", prefix + "p99",
			prefix + "aad", prefix + "mad_median", prefix + "mad_mode",
			prefix + "l1", prefix + "l2", prefix + "l3", prefix + "l4",
			prefix + "l_cv", prefix + "l_skewness", prefix + "l_kurtosis",
			prefix + "quadratic_mean", prefix + "cubic_mean"
		};
	}

	std::vector<float> pointStatBundleAsVector(const PointStatBundle& b) {
		return {
			b.min, b.max, b.mean, b.stddev, b.variance, b.cv, b.skewness, b.kurtosis, b.crr,
			b.mode, b.median, b.iqr,
			b.p01, b.p05, b.p10, b.p20, b.p25, b.p30, b.p40, b.p50, b.p60, b.p70,
			b.p75, b.p80, b.p90, b.p95, b.p99,
			b.aad, b.madMedian, b.madMode,
			b.l1, b.l2, b.l3, b.l4, b.lCV, b.lSkewness, b.lKurtosis,
			b.quadraticMean, b.cubicMean
		};
	}

	float computeProfileArea(const PointStatBundle& bundle) {
		static const double ranks[] = { 0.01, 0.05, 0.10, 0.20, 0.25, 0.30, 0.40, 0.50, 0.60, 0.70, 0.75, 0.80, 0.90, 0.95, 0.99 };
		const float values[] = {
			bundle.p01, bundle.p05, bundle.p10, bundle.p20, bundle.p25, bundle.p30, bundle.p40,
			bundle.p50, bundle.p60, bundle.p70, bundle.p75, bundle.p80, bundle.p90, bundle.p95, bundle.p99
		};
		const size_t nRanks = sizeof(ranks) / sizeof(ranks[0]);

		double area = 0.0;
		for (size_t i = 0; i + 1 < nRanks; ++i) {
			double rankGap = ranks[i + 1] - ranks[i];
			double averageHeight = ((double)values[i] + values[i + 1]) / 2.0 - bundle.min;
			area += rankGap * averageHeight;
		}
		return (float)area;
	}

	size_t assignStratumIndex(double height, const std::vector<double>& breaks) {
		size_t stratumIdx = 0;
		while (stratumIdx < breaks.size() && height >= breaks[stratumIdx]) {
			stratumIdx++;
		}
		return stratumIdx;
	}

	void sortRoundedHeights(std::vector<float>& heights, int multiplier) {
		const size_t numHeights = heights.size();
		if (numHeights < 2) {
			return;
		}

		// 1. each height's step number, and the lowest and highest; a rounded
		//    height sits in the middle of its step, so floor() finds the step
		thread_local std::vector<int64_t> stepNumbers;
		stepNumbers.resize(numHeights);
		int64_t stepMin = INT64_MAX;
		int64_t stepMax = INT64_MIN;
		for (size_t i = 0; i < numHeights; ++i) {
			int64_t step = (int64_t)std::floor((double)heights[i] * multiplier);
			stepNumbers[i] = step;
			stepMin = std::min(stepMin, step);
			stepMax = std::max(stepMax, step);
		}

		// 2. count the heights on each step when the span of steps is not much
		//    larger than the number of heights; otherwise sort the step numbers
		const uint64_t numSteps = (uint64_t)(stepMax - stepMin) + 1;
		const uint64_t maxCountedSteps = 4 * (uint64_t)numHeights + 4096;
		if (numSteps <= maxCountedSteps) {

			// A. count the heights on each step
			thread_local std::vector<uint32_t> stepCounts;
			stepCounts.assign((size_t)numSteps, 0);
			for (size_t i = 0; i < numHeights; ++i) {
				stepCounts[(size_t)(stepNumbers[i] - stepMin)]++;
			}

			// B. write the heights back in step order, each as roundHeight() produced it
			size_t writeIdx = 0;
			for (uint64_t k = 0; k < numSteps; ++k) {
				uint32_t count = stepCounts[(size_t)k];
				if (count == 0) {
					continue;
				}
				double stepNumber = (double)(stepMin + (int64_t)k);
				float height = (float)((stepNumber + 0.5) / multiplier);
				std::fill(heights.begin() + writeIdx, heights.begin() + writeIdx + count, height);
				writeIdx += count;
			}
		}
		else {

			// C. sort the step numbers and write the heights back in that order
			std::sort(stepNumbers.begin(), stepNumbers.end());
			for (size_t i = 0; i < numHeights; ++i) {
				heights[i] = (float)(((double)stepNumbers[i] + 0.5) / multiplier);
			}
		}
	}
}
