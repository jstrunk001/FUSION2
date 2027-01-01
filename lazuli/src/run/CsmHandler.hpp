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
		void skipLasFile(const Extent& e, size_t index) override;
		void handleDem(const Raster<coord_t>& dem, size_t index) override;
		void handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile) override;
		void cleanup() override;
		void reset() override;
		bool doThisProduct() override;
		std::string name() override;

		void describeInPdf(MetadataPdf& pdf) override;

		virtual Raster<csm_t> getBufferedCsm(cell_t tile) const;

		// What the input files contribute to each processing tile
		struct TileCoverage {
			// The files that overlap the tile and its buffer, as positions in the list given
			std::unordered_map<cell_t, std::vector<size_t>> files;
			// The part of the buffered tile inside the canopy models of those files. Hole filling
			// treats its outline as the edge of the data.
			std::unordered_map<cell_t, Extent> dataExtents;
		};
		TileCoverage findTileCoverage(const std::vector<Extent>& files) const;

		// How far outside a block its canopy model must reach for the cells inside to come out as
		// they do in a run of the whole project
		coord_t blockBuffer() const;

		// How far outside its own extent a file can change the canopy model
		coord_t fileReach() const;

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

		// One per file being read. The mutex guards the map itself; each CsmMaker is used
		// only by the thread reading its file.
		std::unordered_map<size_t, std::unique_ptr<CsmMaker>> _csmGenerators;
		std::mutex _csmGeneratorsMutex;

		void _initMetrics();

		TileCoverage _coverage;

		// The distance tileAlign() is given for the buffer around a tile
		coord_t _tileBuffer() const;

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