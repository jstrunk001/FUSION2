#pragma once
#ifndef LP_BANDMETRICCALCULATOR_H
#define LP_BANDMETRICCALCULATOR_H

#include"run_pch.hpp"

namespace lazuli {

	// Computes per-cell intensity and spectral quantile metrics for points above the canopy threshold.
	//
	// Channels: 0 = intensity, 1 = R, 2 = G, 3 = B, 4 = NIR
	// Only channels in enabledChannels (bitmask) are accumulated.
	// Raw values are stored per channel and sorted on demand for exact quantile computation.
	// cleanUp() frees storage after metrics are extracted.
	class BandMetricCalculator {
	public:
		static constexpr size_t NUM_CHANNELS = 5;
		static constexpr size_t CH_INTENSITY = 0;
		static constexpr size_t CH_R = 1;
		static constexpr size_t CH_G = 2;
		static constexpr size_t CH_B = 3;
		static constexpr size_t CH_NIR = 4;

		BandMetricCalculator() = default;

		// Call before any calculators are constructed.
		// enabledChannels: bitmask — bit 0 = intensity, bit 1 = R, bit 2 = G, bit 3 = B, bit 4 = NIR.
		// canopyCutoff: in output units; only points at or above this height are accumulated.
		static void setInfo(uint8_t enabledChannels, coord_t canopyCutoff);

		inline void addPoint(const LasPoint& lp) {
			if (lp.z < _canopy) return;

			if (_enabledChannels & (1u << CH_INTENSITY)) {
				if (!_vals[CH_INTENSITY]) _vals[CH_INTENSITY] = std::make_unique<std::vector<uint32_t>>();
				_vals[CH_INTENSITY]->push_back((uint32_t)lp.intensity);
				_sum[CH_INTENSITY] += lp.intensity;
				_sumSq[CH_INTENSITY] += (double)lp.intensity * lp.intensity;
			}
			_addSpectral(CH_R, lp.r);
			_addSpectral(CH_G, lp.g);
			_addSpectral(CH_B, lp.b);
			_addSpectral(CH_NIR, lp.nir);

			_sorted = false;
		}

		void cleanUp();

		// Common metrics (return nullopt if no canopy points for this channel)
		std::optional<metric_t> mean(size_t channel);
		std::optional<metric_t> stdDev(size_t channel);
		std::optional<metric_t> p25(size_t channel);
		std::optional<metric_t> p50(size_t channel);
		std::optional<metric_t> p75(size_t channel);
		std::optional<metric_t> p95(size_t channel);

		// Advanced metrics
		std::optional<metric_t> p05(size_t channel);
		std::optional<metric_t> p10(size_t channel);
		std::optional<metric_t> p15(size_t channel);
		std::optional<metric_t> p20(size_t channel);
		std::optional<metric_t> p30(size_t channel);
		std::optional<metric_t> p35(size_t channel);
		std::optional<metric_t> p40(size_t channel);
		std::optional<metric_t> p45(size_t channel);
		std::optional<metric_t> p55(size_t channel);
		std::optional<metric_t> p60(size_t channel);
		std::optional<metric_t> p65(size_t channel);
		std::optional<metric_t> p70(size_t channel);
		std::optional<metric_t> p80(size_t channel);
		std::optional<metric_t> p85(size_t channel);
		std::optional<metric_t> p90(size_t channel);
		std::optional<metric_t> p99(size_t channel);

	private:
		inline static uint8_t  _enabledChannels = 0;
		inline static coord_t  _canopy = 0;

		// Raw values per channel; null until first point arrives in that channel.
		std::unique_ptr<std::vector<uint32_t>> _vals[NUM_CHANNELS];
		double _sum[NUM_CHANNELS] = {};
		double _sumSq[NUM_CHANNELS] = {};
		bool _sorted = false;

		inline void _addSpectral(size_t ch, uint16_t v) {
			if (!(_enabledChannels & (1u << ch))) return;
			if (!_vals[ch]) _vals[ch] = std::make_unique<std::vector<uint32_t>>();
			_vals[ch]->push_back(v);
			_sum[ch] += v;
			_sumSq[ch] += (double)v * v;
		}

		void _ensureSorted();
		std::optional<metric_t> _quantile(size_t channel, double q);
	};
}

#endif
