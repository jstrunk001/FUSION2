#pragma once
#ifndef LP_PARAMETERGETTER_H
#define LP_PARAMETERGETTER_H

#include"param_pch.hpp"
#include"..\algorithms\AllAlgorithmTypes.hpp"
#include"Parameter.hpp"
#include"..\utils\GridWindow.hpp"

//This file defines a number of abstract classes designed to be interfaces for the classes in ProductHandler.hpp
//In the production code, the only class inheriting from any of them will be LazuliParameters, but other implementation will be used for data injection in tests
namespace lazuli {


	class SharedParameterGetter {
	public:

		virtual ~SharedParameterGetter() = default;

		virtual const LinearUnit& outUnits() = 0;
		virtual const std::string& unitSingular() = 0;
		virtual const std::string& unitPlural() = 0;
		// Cat 22 followup: vertical-output unit (independent of horizontal outUnits).
		// Used by ProductHandler::getFullFilename and PointMetricParameter::strataNames
		// so height/elevation outputs get a "_Feet"/"_Meters" suffix matching the
		// user's vert-unit choice, not the horizontal unit. For VertUnitRadio::SAME
		// and CUSTOM these return the horizontal unit and its names.
		virtual const LinearUnit& vertUnits() = 0;
		virtual const std::string& vertUnitSingular() = 0;
		virtual const std::string& vertUnitPlural() = 0;
		// Scale factor k: z_output = z_las * k. Returns 1.0 when vertical units match output.
		virtual coord_t vertScaleFactor() = 0;
		virtual const Extent& fullExtent() = 0;
		virtual const std::shared_ptr<Alignment> metricAlign() = 0;
		// The cells of metricAlign() that this run computes and writes: all of them, or those of
		// one block of a block run
		virtual const GridWindow& metricWindow() = 0;
		virtual std::shared_ptr<Raster<bool>> layout() = 0;
		virtual std::mutex& cellMutex(cell_t cell) = 0;
		virtual std::mutex& globalMutex() = 0;
		virtual const std::filesystem::path& outFolder() = 0;
		virtual const std::string& name() = 0;
		virtual bool prependName() = 0;
		virtual int nThread() = 0;
		virtual const std::vector<Extent>& lasExtents() = 0;
		virtual const std::vector<Extent>& demExtents() = 0;
		virtual std::string layoutTileName(cell_t tile) = 0;
		virtual bool isRasterMode() { return false; }
		virtual std::optional<Alignment> firstRasterAlignment() { return std::nullopt; }
	};

	class PointMetricParameterGetter : public virtual SharedParameterGetter {
	public:

		virtual ~PointMetricParameterGetter() = default;

		virtual bool doPointMetrics() = 0;
		virtual bool doFirstReturnMetrics() = 0;
		virtual bool doAllReturnMetrics() = 0;
		virtual bool doStratumMetrics() = 0;
		virtual bool doAdvancedPointMetrics() = 0;
		virtual bool doHeightMetrics() = 0;
		virtual bool doCoverMetrics() = 0;
		virtual bool doIntensityPointMetrics() = 0;
		virtual bool doExactHeights() = 0;
		virtual bool doLegacyMetricFiles() = 0;
		virtual coord_t canopyCutoff() = 0;
        virtual coord_t minHt() = 0;
		virtual coord_t maxHt() = 0;
		virtual coord_t binSize() = 0;
		virtual const std::vector<coord_t>& strataBreaks() = 0;
		virtual const std::vector<std::string>& strataNames() = 0;
	};

	class CsmParameterGetter : public virtual SharedParameterGetter {
	public:

		virtual ~CsmParameterGetter() = default;

		virtual const std::shared_ptr<Alignment> csmAlign() = 0;
		virtual CsmAlgorithm* csmAlgorithm() = 0;
		virtual CsmPostProcessor* csmPostProcessAlgorithm() = 0;
		virtual bool doCsm() = 0;
		virtual bool doCsmMetrics() = 0;
		// For each processing tile, the part covered by the canopy models of the project's files.
		// Empty unless this run is one block of a block run; the block does not know the files
		// farther away, and hole filling depends on where the data of a tile end.
		virtual const std::unordered_map<cell_t, Extent>& tileDataExtents() = 0;
	};

	class TaoParameterGetter : public virtual SharedParameterGetter {
	public:
		virtual ~TaoParameterGetter() = default;

		virtual TaoIdAlgorithm* taoIdAlgorithm() = 0;
		virtual const std::vector<std::unique_ptr<TaoSegmentAlgorithm>>& taoSegAlgorithms() = 0;
		virtual bool doTaos() = 0;
	};

	class FineIntParameterGetter : public virtual SharedParameterGetter {
	public:
		virtual ~FineIntParameterGetter() = default;

		virtual const std::shared_ptr<Alignment> fineIntAlign() = 0;
		virtual coord_t fineIntCanopyCutoff() = 0;
		virtual bool doFineInt() = 0;
	};

	class TopoParameterGetter : public virtual SharedParameterGetter {
	public:
		virtual ~TopoParameterGetter() = default;

		virtual bool doTopo() = 0;
		// The cells of metricAlign() for which the mean elevation is needed: metricWindow() and the
		// cells around it that the topographic metrics look at
		virtual GridWindow topoWindow() = 0;
		// Elevations for topoWindow() and, in a whole run, for the surroundings of the project. Cells
		// with no value in elev are taken from the DEM files.
		virtual Raster<coord_t> bufferedElev(const Raster<coord_t>& elev) = 0;
		virtual const std::vector<coord_t>& topoWindows() = 0;
		virtual const std::vector<std::string>& topoWindowNames() = 0;
		virtual bool useRadians() = 0;
	};

	class BandMetricParameterGetter : public virtual SharedParameterGetter {
	public:
		virtual ~BandMetricParameterGetter() = default;

		virtual bool doIntensityMetrics() = 0;
		virtual bool doSpectralMetrics() = 0;
		virtual bool doAdvancedBandMetrics() = 0;
		virtual coord_t bandCanopyCutoff() = 0;
	};

	// Cat 33: Acquisition QA Report accessors used by QaHandler.
	class QaParameterGetter : public virtual SharedParameterGetter {
	public:
		virtual ~QaParameterGetter() = default;

		virtual bool doQaReport() = 0;
		virtual bool doGroundReturnsRaster() = 0;
		virtual coord_t targetPulseDensity() = 0;       // pulses per m^2
		virtual coord_t pulseDensityTolerance() = 0;    // fraction in [0, 1)
		virtual std::shared_ptr<Alignment> qaAlign10m() = 0;
		virtual std::shared_ptr<Alignment> groundReturnAlign() = 0;
	};

	// Cat 34: Flightline Vector Layer accessor used by FlightlineHandler.
	class FlightlineParameterGetter : public virtual SharedParameterGetter {
	public:
		virtual ~FlightlineParameterGetter() = default;

		virtual bool doFlightlineVector() = 0;
	};

	//this class should contain all the functions necessary simply for accessing parameters
	class ParameterGetter :
		public PointMetricParameterGetter,
		public CsmParameterGetter,
		public TaoParameterGetter,
		public FineIntParameterGetter,
		public TopoParameterGetter,
		public BandMetricParameterGetter,
		public QaParameterGetter,
		public FlightlineParameterGetter
	{
	public:
		virtual ~ParameterGetter() = default;
	};

	//this class contains the additional functions necessary for managing parameters,
    //such as updating their units, rendering the gui, etc
    //these functions are not intended to be used by the product handlers, but rather by the main program
	class ParameterManager : public ParameterGetter {
	public:
        virtual ~ParameterManager() = default;

		virtual bool prepareForRun() = 0;
		virtual void cleanAfterRun() = 0;
		virtual void reset() = 0;

		template<class PARAMETER>
		PARAMETER& getParam();

		template<class PARAMETER>
		const PARAMETER& getParam() const;

		template<class T>
		void renderGui();

		virtual void importBoostAndUpdateUnits() = 0;
		virtual void updateUnits() = 0;
		virtual void setPrevUnits(const LinearUnit& u) = 0;
		virtual const LinearUnit& prevUnits() = 0;
		// Cat 22 followup: vert-unit equivalent of prevUnits.  Lets per-parameter
		// updateUnits() detect a vert-unit change and reset vertical-quantity
		// defaults (canopy cutoff, strata, minht/maxht) — Cat 11's existing
		// horizontal-only check missed this entirely.
		virtual void setPrevVertUnits(const LinearUnit& u) = 0;
		virtual const LinearUnit& prevVertUnits() = 0;

		virtual LasReader getLas(size_t i) = 0;
		virtual std::unique_ptr<PointSource> getRasterPointSource(size_t i) = 0;
		virtual std::optional<LinearUnit> lasZUnits() = 0;

        virtual bool demExists() = 0;
		virtual std::unique_ptr<DemAlgoApplier> demAlgorithm(LasReader&& l) = 0;
		virtual std::unique_ptr<DemAlgoApplier> demAlgorithm(std::unique_ptr<PointSource> src) = 0;

		//userCrsSpecification() returns what the user actually selected. It may be an empty crs, indicating no particular preference
		virtual const CoordRef& userCrsSpecification() = 0;
		//outputCrs() returns the actual crs being used. It will only be empty in rare circumstances
		virtual const CoordRef& outputCrs() = 0;

		virtual std::shared_ptr<VectorDataset<Polygon>> lasFileLayout() = 0;
		virtual std::shared_ptr<VectorDataset<Polygon>> demFileLayout() = 0;

		virtual const std::vector<std::shared_ptr<LasFilter>>& filters() = 0;
		virtual bool overlapsAoI(const Extent& e) = 0;

		// Filter a span of already-normalized LasPoints using the AOI.
		// Only active for Vector AOI type; returns the span unchanged for all other types.
		// Thread-safe (mutex inside AoIParameter for geometry queries).
		virtual std::span<LasPoint> filterSpanAoI(std::span<LasPoint> view) = 0;

		virtual size_t tileFileSize() = 0;

		//this fuction is intended to produce matadata only for parameters not associated with a single product
		virtual void describeParameters(MetadataPdf& pdf) = 0;

		enum class ParseResults {
			invalidOpts, helpPrinted, validOpts, guiRequested
		};
		virtual ParseResults parseArgs(const std::vector<std::string>& args) = 0;
		virtual ParseResults parseIni(const std::string& path) = 0;

		virtual std::ostream& writeOptions(std::ostream& out, ParamCategory cat) const = 0;

		virtual void setDebugRun(bool v, int n = 5, int w = 5) {}
		virtual bool isDebugRun() { return false; }
		virtual int debugRunN() { return 5; }
		virtual int debugRunW() { return 5; }

		virtual void setCheckUnitsMode(bool v) {}
		virtual bool isCheckUnitsMode() { return false; }

		// When true, LazuliController::processFullArea returns immediately after
		// pm.prepareForRun() succeeds — populates layout/lasExtents/demExtents
		// (which the GUI Map tab consumes) without running any product handlers.
		virtual void setMapPreviewMode(bool v) {}
		virtual bool isMapPreviewMode() { return false; }

		virtual bool verboseLogging() { return false; }

		// Number of metric cells around a block needed by topographic metrics
		// (at least 1 for the 3x3 focal window, plus the largest TPI radius).
		virtual rowcol_t topoReach() { return 1; }

		// Block-run options (--block-size for the coordinator, --block-window for each child process).
		virtual coord_t blockSize() { return 0; }
		virtual bool isBlockChild() { return false; }

		const int maxLazuliFileName = 75;
#ifdef _WIN32
		const int maxTotalFilePath = 250;
#else
		const int maxTotalFilePath = 4000;
#endif
	};

    void setParameterManager(ParameterManager* pm);
    ParameterManager& parameterManager();

	template<class PARAMETER>
	inline PARAMETER& ParameterManager::getParam()
	{
        return *ParameterRegistrar::get().getParameter<PARAMETER>();
	}
	template<class PARAMETER>
	inline const PARAMETER& ParameterManager::getParam() const
	{
        return *ParameterRegistrar::get().getParameter<PARAMETER>();
	}
	template<class T>
	void ParameterManager::renderGui()
	{
        getParam<T>().renderGui();
	}
}

#endif