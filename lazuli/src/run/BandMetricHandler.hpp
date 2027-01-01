#pragma once
#ifndef LP_BANDMETRICHANDLER_H
#define LP_BANDMETRICHANDLER_H

#include"ProductHandler.hpp"
#include"BandMetricCalculator.hpp"

namespace lazuli {
	class BandMetricHandler : public ProductHandler {
	public:
		using ParamGetter = BandMetricParameterGetter;
		BandMetricHandler(ParamGetter* p);
		HANDLER_REGISTER_DECLARATION;

		void prepareForRun() override;
		void handlePoints(const std::span<LasPoint>& points, const Extent& e, size_t index) override;
		void finishLasFile(const Extent& e, size_t index) override;
		void skipLasFile(const Extent& e, size_t index) override;
		void handleDem(const Raster<coord_t>& dem, size_t index) override;
		void handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile) override;
		void cleanup() override;
		void reset() override;
		bool doThisProduct() override;
		std::string name() override;
		void describeInPdf(MetadataPdf& pdf) override;

	private:
		ParamGetter* _getter;

		// nLaz[cell] = number of LAS files that still have unfinished points for this cell
		Raster<int> _nLaz;
		// One BandMetricCalculator per output cell
		std::unique_ptr<Raster<BandMetricCalculator>> _bmc;

		// Per-channel-per-metric output rasters
		struct BandRaster {
			std::string name;          // e.g. "IntensityP25" or "SpectralP50_R"
			size_t      channel;       // BandMetricCalculator channel index
			using MetricFunc = std::optional<metric_t>(BandMetricCalculator::*)(size_t);
			MetricFunc  fun;
			TiledMetricRaster raster;
		};
		std::vector<BandRaster> _metrics;

		uint8_t _enabledChannels = 0;
		// true if spectral bands were found in any input file
		bool _hasSpectral = false;
		// which spectral channels are actually present (bits 1-4)
		uint8_t _presentSpectral = 0;

		void _initMetrics();
		void _processBMCCell(cell_t cell);

		static constexpr const char* _chPrefix[BandMetricCalculator::NUM_CHANNELS] = {
			"Intensity", "Red", "Green", "Blue", "NIR"
		};
	};
}

#endif
