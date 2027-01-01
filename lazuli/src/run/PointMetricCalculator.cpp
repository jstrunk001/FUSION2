#include"run_pch.hpp"
#include"PointMetricCalculator.hpp"
#include<iomanip>
#include<sstream>

namespace lazuli {

	namespace {
		const float noValue = std::numeric_limits<float>::quiet_NaN();

		// Two-digit stratum label, as FUSION2 writes it (00, 01, ...)
		std::string stratumLabel(size_t stratumIdx) {
			std::ostringstream label;
			label << std::setw(2) << std::setfill('0') << stratumIdx;
			return label.str();
		}
	}

	void RunningStats::merge(const RunningStats& other)
	{
		if (other.count == 0) {
			return;
		}
		if (count == 0) {
			*this = other;
			return;
		}
		int64_t combinedCount = count + other.count;
		sum += other.sum;
		double delta = other.mean - mean;
		mean += delta * (double)other.count / (double)combinedCount;
		sumSqDev += other.sumSqDev + delta * delta * (double)count * (double)other.count / (double)combinedCount;
		count = combinedCount;
		min = std::min(min, other.min);
		max = std::max(max, other.max);
	}

	void PointMetricCalculator::setInfo(const Settings& settings)
	{
		_settings = settings;
		_settings.doIntensityStrata = settings.doStrataGroup && settings.doIntensityGroup;
		if (_settings.strataBreaks.empty()) {
			_settings.doStrataGroup = false;
			_settings.doIntensityStrata = false;
		}

		std::ostringstream oss;
		oss << "[verbose] PMC::setInfo canopy=" << _settings.canopyCutoff
			<< " roundingMultiplier=" << _settings.roundingMultiplier
			<< " cellArea=" << _settings.cellArea
			<< " groups(ht,cover,int,strata)=" << _settings.doHtGroup << _settings.doCoverGroup
			<< _settings.doIntensityGroup << _settings.doStrataGroup
			<< " strataBreaks=" << _settings.strataBreaks.size();
		LazuliLogger::getLogger().logVerbose(oss.str());
	}

	std::vector<std::string> PointMetricCalculator::htBandNames()
	{
		std::vector<std::string> names = fusionstats::pointStatBundleColumnNames("ht_");
		names.push_back("ht_profile_area");
		return names;
	}

	std::vector<std::string> PointMetricCalculator::coverBandNames()
	{
		std::vector<std::string> names = { "canopy_cover", "point_density" };
		for (int returnNumber = 1; returnNumber <= 9; ++returnNumber) {
			names.push_back("r" + std::to_string(returnNumber) + "count");
		}
		for (const char* name : { "allcover", "afcover", "allabovemean", "allabovemode", "afabovemean", "afabovemode" }) {
			names.push_back(name);
		}
		return names;
	}

	std::vector<std::string> PointMetricCalculator::intensityBandNames()
	{
		return fusionstats::pointStatBundleColumnNames("int_");
	}

	std::vector<std::string> PointMetricCalculator::strataBandNames()
	{
		std::vector<std::string> names;
		if (!_settings.doStrataGroup) {
			return names;
		}
		size_t nStrata = _settings.strataBreaks.size() + 1;

		// 1. per height stratum: density, count, proportion, and four statistics
		for (size_t s = 0; s < nStrata; ++s) {
			std::string prefix = "stratum_" + stratumLabel(s) + "_";
			names.push_back("density_stratum_" + stratumLabel(s));
			for (const char* stat : { "count", "proportion", "mean", "stddev", "min", "max" }) {
				names.push_back(prefix + stat);
			}
		}

		// 2. per intensity stratum: the same, without density
		if (_settings.doIntensityStrata) {
			for (size_t s = 0; s < nStrata; ++s) {
				std::string prefix = "intstratum_" + stratumLabel(s) + "_";
				for (const char* stat : { "count", "proportion", "mean", "stddev", "min", "max" }) {
					names.push_back(prefix + stat);
				}
			}
		}
		return names;
	}

	void PointMetricCalculator::merge(PointMetricCalculator& other)
	{
		if (!other.hasPoints()) {
			return;
		}
		if (!_data) {
			_data = std::move(other._data);
			return;
		}
		CellData& d = *_data;
		CellData& o = *other._data;

		// 1. counts
		d.counts.totalReturns += o.counts.totalReturns;
		d.counts.firstReturns += o.counts.firstReturns;
		d.counts.canopyReturns += o.counts.canopyReturns;
		for (size_t i = 0; i < d.counts.returnNumberCounts.size(); ++i) {
			d.counts.returnNumberCounts[i] += o.counts.returnNumberCounts[i];
		}

		// 2. canopy heights and intensities: take over the other's arrays
		for (std::vector<float>& part : o.heightParts) {
			d.heightParts.push_back(std::move(part));
		}
		for (std::vector<uint16_t>& part : o.intensityParts) {
			d.intensityParts.push_back(std::move(part));
		}

		// 3. strata
		auto mergeStrata = [](std::vector<RunningStats>& into, const std::vector<RunningStats>& from) {
			if (from.empty()) {
				return;
			}
			if (into.empty()) {
				into = from;
				return;
			}
			for (size_t s = 0; s < into.size() && s < from.size(); ++s) {
				into[s].merge(from[s]);
			}
		};
		mergeStrata(d.strata, o.strata);
		mergeStrata(d.intensityStrata, o.intensityStrata);

		other.cleanUp();
	}

	void PointMetricCalculator::computeResults(Results& out)
	{
		// 1. put the values of every file into one array each, reused from cell to cell
		CellData& d = *_data;
		thread_local std::vector<float> heights;
		thread_local std::vector<uint16_t> intensities;
		heights.clear();
		intensities.clear();
		for (const std::vector<float>& part : d.heightParts) {
			heights.insert(heights.end(), part.begin(), part.end());
		}
		for (const std::vector<uint16_t>& part : d.intensityParts) {
			intensities.insert(intensities.end(), part.begin(), part.end());
		}

		// 2. compute the bands
		computeResults(d.counts, heights, intensities,
			d.strata.empty() ? nullptr : d.strata.data(),
			d.intensityStrata.empty() ? nullptr : d.intensityStrata.data(), out);
	}

	void PointMetricCalculator::computeResults(const CellCounts& counts, std::vector<float>& heights,
		const std::vector<uint16_t>& intensities, const RunningStats* strata,
		const RunningStats* intensityStrata, Results& out)
	{
		const double total = (double)counts.totalReturns;
		const double first = (double)counts.firstReturns;

		// 1. height statistics of the canopy returns, and how many lie above
		//    the cell's mean and mode (for the cover group)
		int64_t returnsAboveMean = 0;
		int64_t returnsAboveMode = 0;
		if (_settings.doHtGroup || _settings.doCoverGroup) {
			out.ht.clear();
			if (!heights.empty()) {

				// A. order the heights: by counting when rounded, by sorting when exact
				if (_settings.roundingMultiplier > 0) {
					fusionstats::sortRoundedHeights(heights, _settings.roundingMultiplier);
				}
				else {
					std::sort(heights.begin(), heights.end());
				}

				// B. the 39 statistics plus the profile area
				fusionstats::PointStatBundle bundle = fusionstats::computePointStatBundleFromSorted(heights);
				out.ht = fusionstats::pointStatBundleAsVector(bundle);
				out.ht.push_back(fusionstats::computeProfileArea(bundle));

				// C. canopy returns above the mean and above the mode
				for (float height : heights) {
					if (height > bundle.mean) {
						returnsAboveMean++;
					}
					if (height > bundle.mode) {
						returnsAboveMode++;
					}
				}
			}
			else {
				out.ht.assign(htBandCount, noHeightValue);
			}
		}

		// 2. cover and counts
		if (_settings.doCoverGroup) {
			out.cover.clear();
			out.cover.push_back((float)(100.0 * (double)counts.canopyReturns / total));
			out.cover.push_back((float)(total / _settings.cellArea));
			for (int64_t returnCount : counts.returnNumberCounts) {
				out.cover.push_back((float)returnCount);
			}
			out.cover.push_back((float)(100.0 * (double)counts.canopyReturns / total));
			out.cover.push_back(first > 0 ? (float)(100.0 * (double)counts.canopyReturns / first) : noValue);
			out.cover.push_back((float)(100.0 * (double)returnsAboveMean / total));
			out.cover.push_back((float)(100.0 * (double)returnsAboveMode / total));
			out.cover.push_back(first > 0 ? (float)(100.0 * (double)returnsAboveMean / first) : noValue);
			out.cover.push_back(first > 0 ? (float)(100.0 * (double)returnsAboveMode / first) : noValue);
		}

		// 3. intensity statistics of the canopy returns
		if (_settings.doIntensityGroup) {
			out.intensity.clear();
			if (!intensities.empty()) {
				std::vector<float> intensityValues(intensities.begin(), intensities.end());
				fusionstats::PointStatBundle bundle = fusionstats::computePointStatBundle(std::move(intensityValues));
				out.intensity = fusionstats::pointStatBundleAsVector(bundle);
			}
			else {
				out.intensity.assign(intensityBandCount, noHeightValue);
			}
		}

		// 4. strata: an empty stratum has count, proportion, and density 0 and
		//    the no-height value for its statistics
		if (_settings.doStrataGroup) {
			out.strata.clear();
			size_t nStrata = _settings.strataBreaks.size() + 1;
			auto addStratum = [&](const RunningStats* stratumStats, size_t s, bool withDensity) {
				RunningStats stats = stratumStats ? stratumStats[s] : RunningStats();
				if (withDensity) {
					out.strata.push_back((float)((double)stats.count / _settings.cellArea));
				}
				out.strata.push_back((float)stats.count);
				out.strata.push_back((float)((double)stats.count / total));
				if (stats.count > 0) {
					out.strata.push_back((float)stats.reportedMean());
					out.strata.push_back((float)std::sqrt(stats.sampleVariance()));
					out.strata.push_back(stats.min);
					out.strata.push_back(stats.max);
				}
				else {
					out.strata.insert(out.strata.end(), 4, noHeightValue);
				}
			};
			for (size_t s = 0; s < nStrata; ++s) {
				addStratum(strata, s, true);
			}
			if (_settings.doIntensityStrata) {
				for (size_t s = 0; s < nStrata; ++s) {
					addStratum(intensityStrata, s, false);
				}
			}
		}
	}
}
