#pragma once
#ifndef LP_RUNPARAMETERS_H
#define LP_RUNPARAMETERS_H

#include"param_pch.hpp"
#include"Parameter.hpp"
#include"ParameterGetter.hpp"
#include"..\utils\MetadataPdf.hpp"

namespace lazuli {

	class DemAlgorithm;

	class LazuliParameters : public ParameterManager {

	public:
		LazuliParameters();
		LazuliParameters(const LazuliParameters&) = delete;
		LazuliParameters(LazuliParameters&&) = delete;

		bool prepareForRun() override;
		void cleanAfterRun() override;
		void reset() override;

		void importBoostAndUpdateUnits() override;
		void updateUnits() override;
		void setPrevUnits(const LinearUnit& u) override;
		const LinearUnit& prevUnits() override;
		void setPrevVertUnits(const LinearUnit& u) override;
		const LinearUnit& prevVertUnits() override;

		const LinearUnit& outUnits() override;
		const std::string& unitSingular() override;
		const std::string& unitPlural() override;
		const LinearUnit& vertUnits() override;
		const std::string& vertUnitSingular() override;
		const std::string& vertUnitPlural() override;
		coord_t vertScaleFactor() override;

		const std::vector<Extent>& lasExtents() override;
		const std::vector<Extent>& demExtents() override;
		LasReader getLas(size_t i) override;
		std::unique_ptr<PointSource> getRasterPointSource(size_t i) override;
		bool isRasterMode() override;
		std::optional<Alignment> firstRasterAlignment() override;
		std::optional<LinearUnit> lasZUnits() override;

		std::unique_ptr<DemAlgoApplier> demAlgorithm(LasReader&& l) override;
		std::unique_ptr<DemAlgoApplier> demAlgorithm(std::unique_ptr<PointSource> src) override;
        bool demExists() override;

		const CoordRef& userCrsSpecification() override;
		const CoordRef& outputCrs() override;

		const Extent& fullExtent() override;
		const std::shared_ptr<Alignment> metricAlign() override;
		const GridWindow& metricWindow() override;
		const std::shared_ptr<Alignment> csmAlign() override;
		const std::unordered_map<cell_t, Extent>& tileDataExtents() override;
		const std::shared_ptr<Alignment> fineIntAlign() override;
		std::shared_ptr<Raster<bool>> layout() override;
		std::string layoutTileName(cell_t tile) override;

		std::shared_ptr<VectorDataset<Polygon>> lasFileLayout() override;
		std::shared_ptr<VectorDataset<Polygon>> demFileLayout() override;

		std::mutex& cellMutex(cell_t cell) override;
		std::mutex& globalMutex() override;

		const std::vector<std::shared_ptr<LasFilter>>& filters() override;
		coord_t minHt() override;
		coord_t maxHt() override;
		bool overlapsAoI(const Extent& e) override;
		std::span<LasPoint> filterSpanAoI(std::span<LasPoint> view) override;

		CsmAlgorithm* csmAlgorithm() override;
		CsmPostProcessor* csmPostProcessAlgorithm() override;

		int nThread() override;
		coord_t binSize() override;
		size_t tileFileSize() override;

		coord_t canopyCutoff() override;
		const std::vector<coord_t>& strataBreaks() override;
		const std::vector<std::string>& strataNames() override;

		TaoIdAlgorithm* taoIdAlgorithm() override;
		const std::vector<std::unique_ptr<TaoSegmentAlgorithm>>& taoSegAlgorithms() override;


		GridWindow topoWindow() override;
		rowcol_t topoReach() override;
		Raster<coord_t> bufferedElev(const Raster<coord_t>& unbufferedElev) override;
		const std::vector<coord_t>& topoWindows() override;
		const std::vector<std::string>& topoWindowNames() override;
		bool useRadians() override;

		const std::filesystem::path& outFolder() override;
		const std::string& name() override;
		bool prependName() override;
		void describeParameters(MetadataPdf& pdf) override;

		coord_t fineIntCanopyCutoff() override;

		bool doPointMetrics() override;
		bool doFirstReturnMetrics() override;
		bool doAllReturnMetrics() override;
		bool doAdvancedPointMetrics() override;
		bool doCsm() override;
		bool doCsmMetrics() override;
		bool doTaos() override;
		bool doFineInt() override;
		bool doTopo() override;
		bool doStratumMetrics() override;
		bool doHeightMetrics() override;
		bool doCoverMetrics() override;
		bool doIntensityPointMetrics() override;
		bool doExactHeights() override;
		bool doLegacyMetricFiles() override;

		bool doIntensityMetrics() override;
		bool doSpectralMetrics() override;
		bool doAdvancedBandMetrics() override;
		coord_t bandCanopyCutoff() override;

		// Cat 33: QA Report accessors
		bool doQaReport() override;
		bool doGroundReturnsRaster() override;
		coord_t targetPulseDensity() override;
		coord_t pulseDensityTolerance() override;
		std::shared_ptr<Alignment> qaAlign10m() override;
		std::shared_ptr<Alignment> groundReturnAlign() override;

		// Cat 34: Flightline Vector Layer accessor
		bool doFlightlineVector() override;

		ParseResults parseArgs(const std::vector<std::string>& args) override;
		ParseResults parseIni(const std::string& path) override;

		std::ostream& writeOptions(std::ostream& out, ParamCategory cat) const override;

		void setDebugRun(bool v, int n = 5, int w = 5) override { _debugRun = v; _debugN = n; _debugW = w; }
		bool isDebugRun() override { return _debugRun; }
		int debugRunN() override { return _debugN; }
		int debugRunW() override { return _debugW; }

		void setCheckUnitsMode(bool v) override { _checkUnitsMode = v; }
		bool isCheckUnitsMode() override { return _checkUnitsMode; }

		void setMapPreviewMode(bool v) override { _mapPreviewMode = v; }
		bool isMapPreviewMode() override { return _mapPreviewMode; }

		bool verboseLogging() override;

		coord_t blockSize() override { return _blockSize; }
		bool isBlockChild() override { return _blockWindowSpec.has_value(); }

	private:

		bool _debugRun = false;
		int _debugN = 5;
		int _debugW = 5;
		bool _checkUnitsMode = false;
		bool _mapPreviewMode = false;
		coord_t _blockSize = 0;
		std::optional<std::array<rowcol_t, 4>> _blockWindowSpec;
		GridWindow _metricWindow;
		std::unordered_map<cell_t, Extent> _tileDataExtents;
		LinearUnit _prevUnits;
		LinearUnit _prevVertUnit{ linearUnitPresets::unknownLinear };
		// Cat 22 followup: cached resolution of VertUnitsParameter against the
		// current horizontal output unit.  Refreshed at every updateUnits()
		// call so const-ref accessors (vertUnits/Singular/Plural) have stable
		// storage to return without recomputing on every call.
		LinearUnit _vertUnit{ linearUnitPresets::unknownLinear };
		std::string _vertUnitSingular{ "Unit" };
		std::string _vertUnitPlural{ "Units" };

		size_t _cellMutCount = 10000;
		std::unique_ptr<std::vector<std::mutex>> _cellMuts;
		std::mutex _globalMut;

		std::vector<std::string> _failedLas;

		std::shared_ptr<Raster<bool>> _layout;
		std::vector<Extent> _demExtents;

		std::shared_ptr<void> _pdf;
	};


}

#endif