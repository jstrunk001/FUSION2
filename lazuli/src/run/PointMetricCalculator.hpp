#pragma once
#ifndef lp_pointmetriccalculator_h
#define lp_pointmetriccalculator_h

#include"run_pch.hpp"
#include"FusionPointStats.hpp"
#include<array>
#include<limits>

namespace lazuli {

	// Count, sum, sum of squared deviations, minimum, and maximum of a stream
	// of values, kept without storing the values. Two partial sets combine
	// exactly (Chan et al. 1979), so cells that span several LAS files merge
	// correctly. Used for the per-stratum statistics, which need only these
	// numbers. The mean reported is sum / count, as FUSION2 computes it; the
	// running mean is used only to update the sum of squared deviations.
	struct RunningStats {
		int64_t count = 0;
		double sum = 0.;
		double mean = 0.;
		double sumSqDev = 0.;
		float min = std::numeric_limits<float>::max();
		float max = std::numeric_limits<float>::lowest();

		inline void add(float value) {
			count++;
			sum += value;
			double delta = value - mean;
			mean += delta / (double)count;
			sumSqDev += delta * (value - mean);
			min = std::min(min, value);
			max = std::max(max, value);
		}

		void merge(const RunningStats& other);

		// The mean as FUSION2 computes it: the sum divided by the count
		double reportedMean() const {
			return (count > 0) ? sum / (double)count : 0.;
		}

		// Variance with an n - 1 divisor, matching FUSION2's stratum statistics
		double sampleVariance() const {
			return (count > 1) ? sumSqDev / (double)(count - 1) : 0.;
		}
	};

	// How many returns fall in one metric cell
	struct CellCounts {
		int64_t totalReturns = 0;
		int64_t firstReturns = 0;
		int64_t canopyReturns = 0;
		std::array<int64_t, 9> returnNumberCounts{};
	};

	// Collects the returns that fall in one metric cell and computes the
	// FUSION2 gridmetrics bands for it. The formulas are FUSION2's (see
	// FusionPointStats.hpp); this class decides which returns feed which band,
	// following FUSION2 gridmetrics:
	//  - heights and intensities of returns at or above the canopy cutoff feed
	//    the ht_* and int_* bands; heights are rounded unless exact heights
	//    were requested
	//  - every return counts toward cover, point density, return-number
	//    counts, and strata, compared with unrounded heights
	class PointMetricCalculator {
	public:

		// Run-wide settings. Set once with setInfo() before any points are added.
		struct Settings {
			coord_t canopyCutoff = 2.;
			int roundingMultiplier = 0;          // 0: exact heights; 50: 2 cm steps; 16: 1/16 ft steps
			std::vector<double> strataBreaks;    // height strata breaks; empty: no strata
			double cellArea = 1.;                // horizontal area of one metric cell, for densities
			bool doHtGroup = true;
			bool doCoverGroup = true;
			bool doIntensityGroup = true;
			bool doStrataGroup = false;
			bool doIntensityStrata = false;      // intstratum_* bands: strata and intensity groups both on
		};

		// The band values of one cell, one vector per group, in FUSION2 band
		// order. A NaN value means the cell has no value for that band and is
		// written as NoData.
		struct Results {
			std::vector<float> ht;
			std::vector<float> cover;
			std::vector<float> intensity;
			std::vector<float> strata;
		};

		// The value written to ht_* and int_* bands, and to stratum statistics,
		// when a cell has returns but none that qualify (FUSION2's /noheight
		// default). Cells with no returns at all are NoData.
		static constexpr float noHeightValue = 0.f;

		// Band counts of the two statistic groups: 39 statistics, plus
		// ht_profile_area for heights
		static constexpr size_t htBandCount = 40;
		static constexpr size_t intensityBandCount = 39;

		PointMetricCalculator() = default;

		static void setInfo(const Settings& settings);
		static const Settings& settings() { return _settings; }

		// Band names of each group, in the order computeResults() fills them
		static std::vector<std::string> htBandNames();
		static std::vector<std::string> coverBandNames();
		static std::vector<std::string> intensityBandNames();
		static std::vector<std::string> strataBandNames();

		// Position of a return number in returnNumberCounts; index 8 holds
		// return number 0 and 9 or higher, as in FUSION2
		static inline int returnNumberIndex(uint8_t returnNumber) {
			return (returnNumber >= 1 && returnNumber <= 8) ? returnNumber - 1 : 8;
		}

		// Adds one return to this cell. Reading a whole file goes through
		// FileCellAccumulator, which gives the same results with far fewer
		// memory requests; its unit tests compare it with this function.
		inline void addPoint(const LasPoint& lp) {
			CellData& d = _ensureData();
			const double height = lp.z;

			// 1. counts of all returns and of each return number
			d.counts.totalReturns++;
			if (lp.returnNumber == 1) {
				d.counts.firstReturns++;
			}
			d.counts.returnNumberCounts[returnNumberIndex(lp.returnNumber)]++;

			// 2. strata, which include every return
			if (_settings.doStrataGroup) {
				size_t stratumIdx = fusionstats::assignStratumIndex(height, _settings.strataBreaks);
				if (d.strata.empty()) {
					d.strata.resize(_settings.strataBreaks.size() + 1);
				}
				d.strata[stratumIdx].add((float)height);
				if (_settings.doIntensityStrata) {
					if (d.intensityStrata.empty()) {
						d.intensityStrata.resize(_settings.strataBreaks.size() + 1);
					}
					d.intensityStrata[stratumIdx].add((float)lp.intensity);
				}
			}

			// 3. heights and intensities of returns at or above the canopy cutoff
			if (height >= _settings.canopyCutoff) {
				d.counts.canopyReturns++;
				if (_settings.doHtGroup || _settings.doCoverGroup) {
					if (d.heightParts.empty()) {
						d.heightParts.emplace_back();
					}
					d.heightParts[0].push_back(fusionstats::roundHeight(height, _settings.roundingMultiplier));
				}
				if (_settings.doIntensityGroup) {
					if (d.intensityParts.empty()) {
						d.intensityParts.emplace_back();
					}
					d.intensityParts[0].push_back((uint16_t)lp.intensity);
				}
			}
		}

		// Moves another calculator's returns into this one. Used to fold the
		// part of a cell read from one LAS file into the shared grid when the
		// cell spans several files. other is left empty.
		void merge(PointMetricCalculator& other);

		// True if any return has been added
		bool hasPoints() const { return _data && _data->counts.totalReturns > 0; }

		// Frees this cell's returns once its bands have been computed
		void cleanUp() { _data.reset(); }

		// Computes every enabled group's bands. Call only when hasPoints() is
		// true. May reorder this cell's heights.
		void computeResults(Results& out);

		// Computes every enabled group's bands from a cell's counts and values.
		// Sorts heights in place. strata and intensityStrata point to one entry
		// per stratum, or are null when the cell has none.
		static void computeResults(const CellCounts& counts, std::vector<float>& heights,
			const std::vector<uint16_t>& intensities, const RunningStats* strata,
			const RunningStats* intensityStrata, Results& out);

	private:
		// fills cells directly from its batches
		friend class FileCellAccumulator;

		struct CellData {
			CellCounts counts;
			// Canopy heights (rounded unless exact heights) and intensities,
			// one array per file that has returns in the cell. Keeping each
			// file's array as it is avoids copying when files are combined.
			std::vector<std::vector<float>> heightParts;
			std::vector<std::vector<uint16_t>> intensityParts;
			std::vector<RunningStats> strata;          // one per height stratum
			std::vector<RunningStats> intensityStrata; // intensities, by the same height strata
		};

		// Allocated on the first point, so a cell with no points costs one pointer
		std::unique_ptr<CellData> _data;

		CellData& _ensureData() {
			if (!_data) {
				_data = std::make_unique<CellData>();
			}
			return *_data;
		}

		inline static Settings _settings;
	};
}

#endif
