#pragma once
#ifndef LP_POINTMETRICHANDLER_H
#define LP_POINTMETRICHANDLER_H

#include"ProductHandler.hpp"
#include"PointMetricCalculator.hpp"
#include"FileCellAccumulator.hpp"

namespace lazuli {

	// Computes the FUSION2 gridmetrics point metrics: four groups of bands
	// (height ht_*, cover and counts, intensity int_*, and strata), each
	// written as one multiband GeoTIFF per return type in PointMetrics/.
	// Optionally also writes the older one-file-per-metric layout
	// (HeightMetrics/, StratumMetrics/, IntensityMetrics/) for the metrics
	// that still have a counterpart.
	class PointMetricHandler : public ProductHandler {
	public:
		using ParamGetter = PointMetricParameterGetter;
		PointMetricHandler(ParamGetter* p);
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

		std::filesystem::path pointMetricDir() const;

		// folders of the older one-file-per-metric layout
		std::filesystem::path heightMetricDir() const;
		std::filesystem::path stratumMetricDir() const;
		std::filesystem::path intensityMetricDir() const;

		//protected to make testing easier
	protected:
		Raster<int> _nLaz;

		template<class T>
		using unique_raster = std::unique_ptr<Raster<T>>;
		unique_raster<PointMetricCalculator> _allReturnPMC;
		unique_raster<PointMetricCalculator> _firstReturnPMC;

		enum class ReturnType {
			FIRST, ALL
		};

		// The returns of the point file a thread is reading. Each thread fills its
		// own without locks; finishLasFile computes the cells this file completes
		// and hands the rest to the shared grids above.
		struct FileBuffers {
			std::unique_ptr<Alignment> align; // the metric cells the file covers
			std::unique_ptr<FileCellAccumulator> all;
			std::unique_ptr<FileCellAccumulator> first;
			size_t fileIndex = 0;
			FileCellAccumulator* get(ReturnType r) { return r == ReturnType::ALL ? all.get() : first.get(); }
		};
		static thread_local FileBuffers _tlFile;

		// Starts empty buffers when the thread moves to another file
		void _ensureFileBuffers(const Extent& e, size_t index);

		// The four band groups; the order matches PointMetricCalculator::Results
		enum class MetricGroup {
			HEIGHT, COVER, INTENSITY, STRATA
		};

		// One group's multiband raster for each enabled return type
		struct GroupRasters {
			MetricGroup group;
			std::string fileStem;                  // e.g. "ht_metrics"
			std::vector<std::string> bandNames;
			std::unique_ptr<MultiBandMetricRaster> all;
			std::unique_ptr<MultiBandMetricRaster> first;
			MultiBandMetricRaster* get(ReturnType r) { return r == ReturnType::ALL ? all.get() : first.get(); }
		};
		std::vector<GroupRasters> _groups;

		// A single-band raster per return type, for the older file layout
		struct TwoRasters {
			std::optional<TiledMetricRaster> first;
			std::optional<TiledMetricRaster> all;
			TwoRasters() = default;
			void create(const std::filesystem::path& allPath,
				const std::filesystem::path& firstPath, const Alignment& align);
			TiledMetricRaster* get(ReturnType r);
			void close();
		};

		// One file of the older layout: its name, unit, folder family, and how
		// its value is taken from the cell's band values. A NaN value is NoData.
		using LegacyValueFunc = std::function<float(const PointMetricCalculator::Results&)>;
		enum class LegacyFamily {
			HEIGHT, STRATUM, INTENSITY
		};
		struct LegacyMetric {
			std::string name;
			OutputUnitLabel unit;
			LegacyFamily family;
			LegacyValueFunc value;
			TwoRasters rasters;
		};
		std::vector<LegacyMetric> _legacyMetrics;

		ParamGetter* _getter;

		template<bool ALL_RETURNS, bool FIRST_RETURNS>
		void _assignPointsToCalculators(const std::span<LasPoint>& points);
		// Queues one cell's band values for writing
		void _queueResults(cell_t cell, const PointMetricCalculator::Results& results, ReturnType r);
		// Computes and queues a cell whose returns are all in one calculator
		void _finishSharedCell(cell_t cell, PointMetricCalculator& pmc, ReturnType r);
		Raster<PointMetricCalculator>* _sharedGrid(ReturnType r) { return r == ReturnType::ALL ? _allReturnPMC.get() : _firstReturnPMC.get(); }

		// The rounding step multiplier for the vertical units: 50 for meters,
		// 16 for feet, 0 when exact heights were requested or the units are
		// neither
		int _roundingMultiplier();

		void _initGroups();
		void _initLegacyMetrics();
		std::filesystem::path _returnTypeDir(const std::filesystem::path& base, ReturnType r) const;
		void _writeLegacyVrts();
	};
}

#endif
