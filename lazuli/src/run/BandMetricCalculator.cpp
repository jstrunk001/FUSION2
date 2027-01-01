#include"run_pch.hpp"
#include"BandMetricCalculator.hpp"

namespace lazuli {

	void BandMetricCalculator::setInfo(uint8_t enabledChannels, coord_t canopyCutoff)
	{
		_enabledChannels = enabledChannels;
		_canopy = canopyCutoff;
	}

	void BandMetricCalculator::cleanUp()
	{
		for (size_t i = 0; i < NUM_CHANNELS; ++i) {
			_vals[i].reset();
			_sum[i] = 0;
			_sumSq[i] = 0;
		}
		_sorted = false;
	}

	void BandMetricCalculator::_ensureSorted()
	{
		if (_sorted) return;
		for (size_t i = 0; i < NUM_CHANNELS; ++i) {
			if (_vals[i] && _vals[i]->size() > 1) {
				std::sort(_vals[i]->begin(), _vals[i]->end());
			}
		}
		_sorted = true;
	}

	std::optional<metric_t> BandMetricCalculator::_quantile(size_t channel, double q)
	{
		if (channel >= NUM_CHANNELS || !_vals[channel] || _vals[channel]->empty())
			return std::nullopt;
		_ensureSorted();
		const auto& v = *_vals[channel];
		size_t n = v.size();
		if (n == 1) return (metric_t)v[0];
		double idx = q * (n - 1);
		size_t lo = (size_t)idx;
		size_t hi = lo + 1;
		if (hi >= n) return (metric_t)v[n - 1];
		double frac = idx - lo;
		return (metric_t)(v[lo] + frac * (v[hi] - v[lo]));
	}

	std::optional<metric_t> BandMetricCalculator::mean(size_t channel)
	{
		if (channel >= NUM_CHANNELS || !_vals[channel] || _vals[channel]->empty())
			return std::nullopt;
		return (metric_t)(_sum[channel] / _vals[channel]->size());
	}

	std::optional<metric_t> BandMetricCalculator::stdDev(size_t channel)
	{
		if (channel >= NUM_CHANNELS || !_vals[channel] || _vals[channel]->size() < 2)
			return std::nullopt;
		size_t n = _vals[channel]->size();
		double mu = _sum[channel] / n;
		double variance = (_sumSq[channel] / n) - (mu * mu);
		if (variance < 0) variance = 0;
		return (metric_t)std::sqrt(variance);
	}

	std::optional<metric_t> BandMetricCalculator::p05(size_t ch) { return _quantile(ch, 0.05); }
	std::optional<metric_t> BandMetricCalculator::p10(size_t ch) { return _quantile(ch, 0.10); }
	std::optional<metric_t> BandMetricCalculator::p15(size_t ch) { return _quantile(ch, 0.15); }
	std::optional<metric_t> BandMetricCalculator::p20(size_t ch) { return _quantile(ch, 0.20); }
	std::optional<metric_t> BandMetricCalculator::p25(size_t ch) { return _quantile(ch, 0.25); }
	std::optional<metric_t> BandMetricCalculator::p30(size_t ch) { return _quantile(ch, 0.30); }
	std::optional<metric_t> BandMetricCalculator::p35(size_t ch) { return _quantile(ch, 0.35); }
	std::optional<metric_t> BandMetricCalculator::p40(size_t ch) { return _quantile(ch, 0.40); }
	std::optional<metric_t> BandMetricCalculator::p45(size_t ch) { return _quantile(ch, 0.45); }
	std::optional<metric_t> BandMetricCalculator::p50(size_t ch) { return _quantile(ch, 0.50); }
	std::optional<metric_t> BandMetricCalculator::p55(size_t ch) { return _quantile(ch, 0.55); }
	std::optional<metric_t> BandMetricCalculator::p60(size_t ch) { return _quantile(ch, 0.60); }
	std::optional<metric_t> BandMetricCalculator::p65(size_t ch) { return _quantile(ch, 0.65); }
	std::optional<metric_t> BandMetricCalculator::p70(size_t ch) { return _quantile(ch, 0.70); }
	std::optional<metric_t> BandMetricCalculator::p75(size_t ch) { return _quantile(ch, 0.75); }
	std::optional<metric_t> BandMetricCalculator::p80(size_t ch) { return _quantile(ch, 0.80); }
	std::optional<metric_t> BandMetricCalculator::p85(size_t ch) { return _quantile(ch, 0.85); }
	std::optional<metric_t> BandMetricCalculator::p90(size_t ch) { return _quantile(ch, 0.90); }
	std::optional<metric_t> BandMetricCalculator::p95(size_t ch) { return _quantile(ch, 0.95); }
	std::optional<metric_t> BandMetricCalculator::p99(size_t ch) { return _quantile(ch, 0.99); }
}
