#pragma once
#ifndef LP_CSMHANDLER_H
#define LP_CSMHANDLER_H

#include"ProductHandler.hpp"

namespace lazuli {
	class CsmHandler : public ProductHandler {
	public:
		using ParamGetter = CsmParameterGetter;
		CsmHandler(ParamGetter* p);
		HANDLER_REGISTER_DECLARATION;

		void prepareForRun() override;
		void handlePoints(const std::span<LasPoint>& points, const Extent& e, size_t index) override;
		void finishLasFile(const Extent& e, size_t index) override;
		void handleDem(const Raster<coord_t>& dem, size_t index) override;
		void handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile) override;
		void cleanup() override;
		void reset() override;
		bool doThisProduct() override;
		std::string name() override;

		void describeInPdf(MetadataPdf& pdf) override;

		virtual Raster<csm_t> getBufferedCsm(cell_t tile) const;

		std::filesystem::path csmTempDir() const;
		std::filesystem::path csmDir() const;
		std::filesystem::path csmMetricDir() const;

	protected:
		using CsmMetricFunc = ViewFunc<metric_t, csm_t>;
		struct CSMMetricRaster {
			std::string name;
			CsmMetricFunc fun;
			OutputUnitLabel unit;
			TiledMetricRaster raster;
			std::string pdfDesc;

			CSMMetricRaster(const std::string& name, CsmMetricFunc fun,
				OutputUnitLabel unit, const std::string& pdfDesc);
		};
		std::vector<CSMMetricRaster> _csmMetrics;
		std::string _csmBaseName = "CanopySurfaceModel";

		ParamGetter* _getter;

		std::unordered_map<size_t, std::unique_ptr<CsmMaker>> _csmGenerators;

		void _initMetrics();

		// Pre-built map from tile cell ID → overlapping LAS file indices (3A)
		std::unordered_map<cell_t, std::vector<size_t>> _tileToLasIndex;
		void _buildTileLasIndex();

		// LRU cache of recently-opened temp CSM rasters (3B)
		// Key: LAS file index. Value: full raster (no extent crop).
		// Shared across tile threads — access serialized by _csmCacheMutex.
		static constexpr size_t _csmCacheCapacity = 32;
		mutable std::list<size_t> _csmCacheLru;
		mutable std::unordered_map<size_t, std::pair<std::list<size_t>::iterator, std::shared_ptr<Raster<csm_t>>>> _csmCache;
		mutable std::mutex _csmCacheMutex;
		std::shared_ptr<Raster<csm_t>> _getCachedCsm(size_t lasIdx, const std::filesystem::path& filename) const;

	};
}

#endif