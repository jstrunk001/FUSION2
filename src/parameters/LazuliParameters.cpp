#include"param_pch.hpp"
#include"LazuliParameters.hpp"
#include"AllParameters.hpp"
#include"LazuliGui.hpp"
#include"..\utils\LazuliOSSpecific.hpp"
#include"..\utils\CrsValidator.hpp"
#include"..\run\CsmHandler.hpp"

namespace lazuli {
	namespace {
		// Read a settings file. A setting this version does not know is an error that names the
		// file and the setting: skipping it would run with other settings than the file asks for.
		void storeIniFile(const std::string& path,
			const boost::program_options::options_description& opts,
			boost::program_options::variables_map& vm)
		{
			namespace po = boost::program_options;
			try {
				po::parsed_options parsed = po::parse_config_file(path.c_str(), opts, true);
				for (const auto& opt : parsed.options) {
					if (opt.unregistered) {
						throw po::error("unknown setting '" + opt.string_key + "'");
					}
				}
				po::store(parsed, vm);
			}
			catch (const po::error& e) {
				throw po::error("The settings file " + path + " cannot be read: " + e.what()
					+ ". The file was left as it is. Correct it, or move it out of the way.");
			}
		}
	}
	LazuliParameters::LazuliParameters()
	{
	}
	void LazuliParameters::setPrevUnits(const LinearUnit& u)
	{
		_prevUnits = u;
	}
	const LinearUnit& LazuliParameters::outUnits() 
	{
		return getParam<OutUnitParameter>().unit();
	}
	const LinearUnit& LazuliParameters::prevUnits()
	{
		return _prevUnits;
	}
	void LazuliParameters::setPrevVertUnits(const LinearUnit& u)
	{
		_prevVertUnit = u;
	}
	const LinearUnit& LazuliParameters::prevVertUnits()
	{
		return _prevVertUnit;
	}
	const std::string& LazuliParameters::unitSingular() 
	{
		return getParam<OutUnitParameter>().unitSingularName();
	}
	const std::string& LazuliParameters::unitPlural()
	{
		return getParam<OutUnitParameter>().unitPluralName();
	}
	const LinearUnit& LazuliParameters::vertUnits()
	{
		return _vertUnit;
	}
	const std::string& LazuliParameters::vertUnitSingular()
	{
		return _vertUnitSingular;
	}
	const std::string& LazuliParameters::vertUnitPlural()
	{
		return _vertUnitPlural;
	}
	void LazuliParameters::importBoostAndUpdateUnits()
	{
		//this slightly odd way of ordering things is to ensure that only parameters
		//that weren't specified in the same ini file that changed the units get converted
		getParam<OutUnitParameter>().importFromBoost();
		updateUnits();
		for (Parameter* p : ParameterRegistrar::get()) {
            p->importFromBoost();
		}
	}
	void LazuliParameters::updateUnits() {
		// Cat 22 followup: refresh cached vertical-unit fields FIRST so the
		// per-parameter updateUnits() below see the new vertUnits() and can
		// compare against prevVertUnits() (which was captured by LazuliGui at
		// the end of the previous frame).  For SAME / CUSTOM modes
		// targetVertUnit() returns the horizontal unit so behavior is
		// unchanged for users who haven't picked an independent vert unit.
		_vertUnit = getParam<VertUnitsParameter>().targetVertUnit(outUnits());
		const OutUnitParameter& ou = getParam<OutUnitParameter>();
		_vertUnitSingular = ou.singularFor(_vertUnit);
		_vertUnitPlural   = ou.pluralFor(_vertUnit);

		for (Parameter* p : ParameterRegistrar::get()) {
			p->updateUnits();
        }
		setPrevUnits(outUnits());
	}
	bool LazuliParameters::prepareForRun()
	{
		// Wire verbose flag to logger before any parameter prepareForRun() runs
		LazuliLogger::getLogger().setVerbose(getParam<ComputerParameter>().verboseLogging());

		// Cat 8H.1 — Output CRS type guard runs inside AlignmentParameter::prepareForRun
		// (the first parameter to need the CRS). It bails early if the user pasted a
		// non-CRS PROJ object (e.g. a bare CONVERSION[...] WKT).

		for (Parameter* p : ParameterRegistrar::get()) {
			if (!p->prepareForRun()) {
				return false;
			}
        }

		// Cat 8E — output CRS self-validation (after parameters run so outputCrs() is valid)
		// Returns false if output CRS is geographic — caller sends abort signal.
		if (!CrsValidator::checkOutputCrs(*this)) {
			return false;
		}

		_cellMuts = std::make_unique<std::vector<std::mutex>>(_cellMutCount);

		cell_t targetNCell = tileFileSize() / std::max(sizeof(csm_t), sizeof(intensity_t));
		rowcol_t targetNRowCol = (rowcol_t)std::sqrt(targetNCell);
		coord_t fineCellSize = csmAlign()->xres();
		if (doFineInt()) {
			fineCellSize = std::min(fineCellSize, fineIntAlign()->xres());
		}
		coord_t tileRes = targetNRowCol * fineCellSize;
		Alignment layoutAlign{ *metricAlign(),0,0,tileRes,tileRes};

		_layout = std::make_shared<Raster<bool>>(layoutAlign);
		for (const Extent& e : lasExtents()) {
			for (cell_t cell : CellIterator(*_layout, e, SnapType::out)) {
				_layout->atCellUnsafe(cell).has_value() = true;
			}
		}

		// Set the grid window for this run: the full metric grid, or one block
		// of a block run. When running one block with CSM on, keep each tile's
		// project-wide data extent so hole filling matches a whole run.
		_tileDataExtents.clear();
		if (_blockWindowSpec.has_value()) {
			const auto& spec = *_blockWindowSpec;
			_metricWindow = GridWindow::part(*metricAlign(), spec[0], spec[1], spec[2], spec[3]);
			if (doCsm()) {
				CsmHandler* csmHandler = HandlerRegistrar::get().getHandler<CsmHandler>();
				if (csmHandler != nullptr) {
					_tileDataExtents = csmHandler->findTileCoverage(lasExtents()).dataExtents;
				}
			}
		}
		else {
			_metricWindow = GridWindow::whole(*metricAlign());
		}

		// Project DEM extents to output CRS for map display
		_demExtents.clear();
		const CoordRef& outCrs = outputCrs();
		if (!outCrs.isEmpty()) {
			for (const auto& dfa : getParam<DemParameter>().demFileAligns()) {
				try {
					_demExtents.push_back(QuadExtent(dfa.align, outCrs).outerExtent());
				}
				catch (...) {
					// silently skip unprojectable extents
				}
			}
		}

		return true;
	}
	void LazuliParameters::cleanAfterRun()
	{
		for (Parameter* p : ParameterRegistrar::get()) {
			p->cleanAfterRun();
        }
		_cellMuts.reset();
	}
	void LazuliParameters::reset() {

		_prevUnits = linearUnitPresets::meter;
		_cellMuts.reset();
		_metricWindow = GridWindow();
		_tileDataExtents.clear();
		_blockSize = 0;
		_blockWindowSpec.reset();
		for (Parameter* p : ParameterRegistrar::get()) {
			p->reset();
            p->importFromBoost();
        }
		_pdf.reset();
	}

	const Extent& LazuliParameters::fullExtent()
	{
		return getParam<LasFileParameter>().getFullExtent();
	}

	const CoordRef& LazuliParameters::userCrsSpecification() 
	{
		return getParam<AlignmentParameter>().getCurrentOutCrs();
	}

	const CoordRef& LazuliParameters::outputCrs()
	{
		auto align = metricAlign();
		if (!align) {
			static CoordRef empty;
			return empty;
		}
		return align->crs();
	}

	const std::shared_ptr<Alignment> LazuliParameters::metricAlign()
	{
		return getParam<AlignmentParameter>().metricAlign();
	}
	const GridWindow& LazuliParameters::metricWindow()
	{
		return _metricWindow;
	}
	const std::shared_ptr<Alignment> LazuliParameters::csmAlign()
	{
		return getParam<CsmParameter>().csmAlign();
	}
	const std::unordered_map<cell_t, Extent>& LazuliParameters::tileDataExtents()
	{
		return _tileDataExtents;
	}
	const std::shared_ptr<Alignment> LazuliParameters::fineIntAlign() {
		return getParam<FineIntParameter>().fineIntAlign();
	}
	std::shared_ptr<Raster<bool>> LazuliParameters::layout()
	{
		return _layout;
	}

	std::string LazuliParameters::layoutTileName(cell_t tile)
	{
		auto insertZeroes = [](int value, int maxvalue)->std::string
		{
			size_t nDigits = (size_t)(std::log10(maxvalue) + 1);
			size_t thisDigitCount = std::max(1ull, (size_t)(std::log10(value) + 1));
			return std::string(nDigits - thisDigitCount, '0') + std::to_string(value);
		};

		return "Col" + insertZeroes(layout()->colFromCell(tile) + 1, layout()->ncol()) +
			"_Row" + insertZeroes(layout()->rowFromCell(tile) + 1, layout()->nrow());
	}

	std::shared_ptr<VectorDataset<Polygon>> LazuliParameters::lasFileLayout()
	{
		return getParam<LasFileParameter>().lasFileLayout();
	}

	std::shared_ptr<VectorDataset<Polygon>> LazuliParameters::demFileLayout()
	{
		return getParam<DemParameter>().demFileLayout();
	}

	std::mutex& LazuliParameters::cellMutex(cell_t cell)
	{
		return (*_cellMuts)[cell % _cellMutCount];
	}
	std::mutex& LazuliParameters::globalMutex()
	{
		return _globalMut;
	}


	const std::vector<std::shared_ptr<LasFilter>>& LazuliParameters::filters()
	{
		return getParam<FilterParameter>().filters();
	}
	coord_t LazuliParameters::minHt() 
	{
		return getParam<FilterParameter>().minht();
	}
	coord_t LazuliParameters::maxHt() 
	{
		return getParam<FilterParameter>().maxht();
	}
	bool LazuliParameters::overlapsAoI(const Extent& e)
	{
		return getParam<AoIParameter>().overlapsAoI(e);
	}
	std::span<LasPoint> LazuliParameters::filterSpanAoI(std::span<LasPoint> view)
	{
		return getParam<AoIParameter>().filterSpanInPlace(view);
	}

	CsmAlgorithm* LazuliParameters::csmAlgorithm()
	{
		return getParam<CsmParameter>().csmAlgorithm();
	}

	CsmPostProcessor* LazuliParameters::csmPostProcessAlgorithm()
	{
		return getParam<CsmParameter>().csmPostProcessor();
	}

	const std::vector<Extent>& LazuliParameters::lasExtents()
	{
		return getParam<LasFileParameter>().sortedLasExtents();
	}
	const std::vector<Extent>& LazuliParameters::demExtents()
	{
		return _demExtents;
	}
	LasReader LazuliParameters::getLas(size_t i)
	{
		auto l = getParam<LasFileParameter>().getLas(i);
		for (auto& filter : filters()) {
			l.addFilter(filter);
		}
		getParam<AoIParameter>().addFilter(l);
		return l;
	}
	std::unique_ptr<PointSource> LazuliParameters::getRasterPointSource(size_t i)
	{
		return getParam<LasFileParameter>().getRasterPointSource(i);
	}
	bool LazuliParameters::isRasterMode()
	{
		return getParam<LasFileParameter>().isRasterMode();
	}
	std::optional<Alignment> LazuliParameters::firstRasterAlignment()
	{
		return getParam<LasFileParameter>().firstRasterAlignment();
	}
	std::optional<LinearUnit> LazuliParameters::lasZUnits()
	{
		return getParam<LasFileParameter>().lasZUnits();
	}
	std::unique_ptr<DemAlgoApplier> LazuliParameters::demAlgorithm(LasReader&& l)
	{
		return demAlgorithm(std::make_unique<LasPointSource>(std::move(l)));
	}
	std::unique_ptr<DemAlgoApplier> LazuliParameters::demAlgorithm(std::unique_ptr<PointSource> src)
	{
		auto x = getParam<DemParameter>().demAlgorithm();
		x->setMinMax(minHt(), maxHt());
		// The applier converts the heights of each file from that file's own vertical unit to the
		// output unit, so a folder may mix feet and meters. The scale set here is used only with
		// --vert-unit=custom, where it multiplies heights that are already in one common unit.
		x->setZScale(vertScaleFactor());
		// ISSUE-017: pass the explicit target vertical unit when not in CUSTOM scale mode
		// so VendorRasterApplier converts DEM cells once directly into the output Z unit.
		if (!getParam<VertUnitsParameter>().isCustomMode()) {
			x->setTargetZUnits(vertUnits());
		}
		else {
			x->setTargetZUnits(linearUnitPresets::unknownLinear);
		}
		return x->getApplier(std::move(src), metricAlign()->crs());
	}
	bool LazuliParameters::demExists()
	{
        return getParam<DemParameter>().demExists();
	}
	int LazuliParameters::nThread()
	{
		return getParam<ComputerParameter>().nThread();
	}
	bool LazuliParameters::verboseLogging()
	{
		return getParam<ComputerParameter>().verboseLogging();
	}
	coord_t LazuliParameters::vertScaleFactor()
	{
		const LinearUnit& horizUnit = outUnits();

		// ISSUE-017: read native input Z unit captured before reprojection to outCrs;
		// fall back to horizontal unit when unknown (e.g., LAS without CRS).
		LinearUnit lasZUnit = getParam<LasFileParameter>().firstNativeZUnit();
		if (lasZUnit.isUnknown()) {
			lasZUnit = horizUnit;
		}

		return static_cast<coord_t>(
			getParam<VertUnitsParameter>().scaleFactor(lasZUnit, horizUnit));
	}
	coord_t LazuliParameters::binSize()
	{
		return linearUnitPresets::meter.convertOneFromThis(0.01, outUnits());
	}
	size_t LazuliParameters::tileFileSize() 
	{
		return 250ll * 1024 * 1024; //250 MB
	}
	coord_t LazuliParameters::canopyCutoff() 
	{
		return getParam<PointMetricParameter>().canopyCutoff();
	}
	const std::vector<coord_t>& LazuliParameters::strataBreaks() 
	{
		static std::vector<coord_t> empty;
		return doStratumMetrics() ? getParam<PointMetricParameter>().strata() : empty;
	}
	const std::vector<std::string>& LazuliParameters::strataNames()
	{
		return getParam<PointMetricParameter>().strataNames();
	}
	TaoIdAlgorithm* LazuliParameters::taoIdAlgorithm()
	{
		return getParam<TaoParameter>().taoIdAlgo();
	}
	const std::vector<std::unique_ptr<TaoSegmentAlgorithm>>& LazuliParameters::taoSegAlgorithms()
	{
		return getParam<TaoParameter>().taoSegAlgos();
	}
	rowcol_t LazuliParameters::topoReach()
	{
		rowcol_t reach = 1; // 3x3 focal window (slope, aspect, curvature, TRI)
		if (topoWindows().empty() || !metricAlign()) {
			return reach;
		}
		coord_t maxTopoWindow = topoWindows().back();
		maxTopoWindow = outUnits().convertOneFromThis(maxTopoWindow, metricAlign()->crs().getXYLinearUnits());
		coord_t cellRes = std::min(metricAlign()->xres(), metricAlign()->yres());
		if (cellRes > 0) {
			reach = std::max<rowcol_t>(reach, (rowcol_t)std::ceil(maxTopoWindow / cellRes) + 1);
		}
		return reach;
	}
	GridWindow LazuliParameters::topoWindow()
	{
		if (_metricWindow.isWhole || !metricAlign()) {
			return _metricWindow;
		}
		return GridWindow::widened(*metricAlign(), _metricWindow, topoReach());
	}
	Raster<coord_t> LazuliParameters::bufferedElev(const Raster<coord_t>& unbufferedElev)
	{
		if (!topoWindows().size()) {
			return unbufferedElev;
		}
		coord_t maxTopoWindow = topoWindows()[topoWindows().size() - 1];
		maxTopoWindow = outUnits().convertOneFromThis(maxTopoWindow, unbufferedElev.crs().getXYLinearUnits());
		Extent desiredExtent = bufferExtent(unbufferedElev, maxTopoWindow);

		return getParam<DemParameter>().bufferElevation(unbufferedElev, topoWindow(), desiredExtent);
	}
	const std::vector<coord_t>& LazuliParameters::topoWindows()
	{
		return getParam<TopoParameter>().topoWindows();
	}
	const std::vector<std::string>& LazuliParameters::topoWindowNames()
	{
		return getParam<TopoParameter>().topoWindowNames();
	}
	bool LazuliParameters::useRadians()
	{
		return getParam<TopoParameter>().useRadians();
	}
	const std::filesystem::path& LazuliParameters::outFolder()
	{
		return getParam<OutputParameter>().path();
	}
	const std::string& LazuliParameters::name()
	{
		return getParam<NameParameter>().name();
	}
	bool LazuliParameters::prependName()
	{
		return getParam<NameParameter>().prependName();
	}

	void LazuliParameters::describeParameters(MetadataPdf& pdf)
	{
		getParam<FilterParameter>().describeInPdf(pdf);
		getParam<AlignmentParameter>().describeInPdf(pdf);
		getParam<DemParameter>().demAlgorithm()->describeInPdf(pdf);
	}

	coord_t LazuliParameters::fineIntCanopyCutoff() {
		return getParam<FineIntParameter>().fineIntCutoff();
	}

	bool LazuliParameters::doPointMetrics() {
		return getParam<WhichProductsParameter>().doPointMetrics();
	}
	bool LazuliParameters::doFirstReturnMetrics()
	{
		if (isRasterMode()) {
			return false;
		}
		return getParam<PointMetricParameter>().doFirstReturns();
	}
	bool LazuliParameters::doAllReturnMetrics()
	{
		if (isRasterMode()) {
			return getParam<PointMetricParameter>().doAllReturns() || getParam<PointMetricParameter>().doFirstReturns();
		}
		return getParam<PointMetricParameter>().doAllReturns();
	}
	bool LazuliParameters::doAdvancedPointMetrics()
	{
		return getParam<PointMetricParameter>().doAdvancedPointMetrics();
	}
	bool LazuliParameters::doCsm()
	{
		return getParam<WhichProductsParameter>().doCsm();
	}
	bool LazuliParameters::doCsmMetrics()
	{
		return getParam<CsmParameter>().doCsmMetrics();
	}
	bool LazuliParameters::doTaos()
	{
		return doCsm() && getParam<WhichProductsParameter>().doTao();
	}
	bool LazuliParameters::doFineInt()
	{
		if (isRasterMode()) {
			return false;
		}
		return getParam<WhichProductsParameter>().doFineInt();
	}
	bool LazuliParameters::doTopo()
	{
		return getParam<WhichProductsParameter>().doTopo() && demExists();
	}
	bool LazuliParameters::doStratumMetrics()
	{
		return getParam<PointMetricParameter>().doStratumMetrics();
	}
	bool LazuliParameters::doHeightMetrics()
	{
		return getParam<PointMetricParameter>().doHeightMetrics();
	}
	bool LazuliParameters::doCoverMetrics()
	{
		return getParam<PointMetricParameter>().doCoverMetrics();
	}
	bool LazuliParameters::doIntensityPointMetrics()
	{
		if (isRasterMode()) {
			return false;
		}
		return getParam<PointMetricParameter>().doIntensityMetrics();
	}
	bool LazuliParameters::doExactHeights()
	{
		return getParam<PointMetricParameter>().doExactHeights();
	}
	bool LazuliParameters::doLegacyMetricFiles()
	{
		return getParam<PointMetricParameter>().doLegacyMetricFiles();
	}

	bool LazuliParameters::doIntensityMetrics()
	{
		if (isRasterMode()) {
			return false;
		}
		return getParam<BandMetricParameter>().doIntensityMetrics();
	}
	bool LazuliParameters::doSpectralMetrics()
	{
		if (isRasterMode()) {
			return false;
		}
		return getParam<BandMetricParameter>().doSpectralMetrics();
	}
	bool LazuliParameters::doAdvancedBandMetrics()
	{
		return getParam<PointMetricParameter>().doAdvancedPointMetrics();
	}
	coord_t LazuliParameters::bandCanopyCutoff()
	{
		return getParam<PointMetricParameter>().canopyCutoff();
	}

	// Cat 33: QA Report accessors — delegate to QaParameter.
	bool LazuliParameters::doQaReport()
	{
		if (isRasterMode()) {
			return false;
		}
		return getParam<QaParameter>().doQaReport();
	}
	bool LazuliParameters::doGroundReturnsRaster()
	{
		return getParam<QaParameter>().doGroundReturnsRaster();
	}
	coord_t LazuliParameters::targetPulseDensity()
	{
		return getParam<QaParameter>().targetPulseDensity();
	}
	coord_t LazuliParameters::pulseDensityTolerance()
	{
		return getParam<QaParameter>().pulseDensityTolerance();
	}
	std::shared_ptr<Alignment> LazuliParameters::qaAlign10m()
	{
		return getParam<QaParameter>().qaAlign10m();
	}
	std::shared_ptr<Alignment> LazuliParameters::groundReturnAlign()
	{
		return getParam<QaParameter>().groundReturnAlign();
	}

	// Cat 34: Flightline Vector Layer accessor — delegate to FlightlineParameter.
	bool LazuliParameters::doFlightlineVector()
	{
		if (isRasterMode()) {
			return false;
		}
		return getParam<FlightlineParameter>().doFlightlineVector();
	}

	LazuliParameters::ParseResults LazuliParameters::parseArgs(const std::vector<std::string>& args)
	{
		namespace po = boost::program_options;
		try {
			po::options_description cmdOnlyOpts;
			cmdOnlyOpts.add_options()
				("help", "Print this message and exit")
				("gui", "Display the GUI")
				("ini-file", po::value<std::vector<std::string>>(), "The .ini file containing parameters for this run\n"
					"You may specify this multiple times; values from earlier files will be preferred. "
					"Passing --ini-file also suppresses the auto-load of lazulirecent.ini so prior GUI "
					"sessions cannot bleed into a CLI batch run.")
#ifdef _WIN32
				("nodefault", "Don't use the options stored in lazulidefault.ini")
#endif
					("version", "Print build version and exit")
				("check-units", "Run vertical units diagnostic only, then exit")
				("block-size", po::value<coord_t>(), "Process the project in square blocks of this width (in output horizontal units), each in its own process, with resume and VRT outputs. 0 processes the whole project at once.")
				("block-window", po::value<std::string>(), "Internal: firstRow,firstCol,nRow,nCol of one block of the metric grid.")
				;
			// Debug-run options round-trip through ini so the GUI's debug checkbox
			// and tile counts persist across restarts. Listed separately so they
			// can be added to both cmdOptions AND iniOptions below.
			po::options_description debugOpts;
			debugOpts.add_options()
				("debug-run", po::value<bool>()->implicit_value(true),
					"Limit processing to a NxW tile window from the NW corner (testing only)")
				("debug-n", po::value<int>(), "Debug run: number of tiles in the N-S direction (default 5)")
				("debug-w", po::value<int>(), "Debug run: number of tiles in the W-E direction (default 5)")
				;
			po::positional_options_description pos;
			pos.add("ini-file", -1);

			po::options_description visibleOpts;
			po::options_description hiddenOpts;
			for (Parameter* p : ParameterRegistrar::get()) {
				p->addToCmd(visibleOpts, hiddenOpts);
            }

			po::options_description cmdOptions;
			cmdOptions
				.add(cmdOnlyOpts)
				.add(debugOpts)
				.add(visibleOpts)
				.add(hiddenOpts)
				;

			po::options_description iniOptions;
			iniOptions
				.add(debugOpts)
				.add(visibleOpts)
				.add(hiddenOpts)
				;


			po::variables_map vmFull;
			po::store(po::command_line_parser(args)
				.options(cmdOptions)
				.run(), vmFull);
			po::notify(vmFull);

			// Precedence (boost::program_options::store is first-value-wins for scalars,
			// append for vectors). Load order from highest priority to lowest:
			//   1. CLI args (already stored above)
			//   2. --ini-file= (explicit user intent; loaded NEXT so its scalars win
			//      over both ini autoloads, and its las=/dem= entries are not
			//      contaminated by recent.ini's prior-session paths)
			//   3. lazulirecent.ini (session-resume for GUI; SKIPPED when --ini-file=
			//      is given so CLI batch runs are not polluted by prior GUI session)
			//   4. lazulidefault.ini (platform/install defaults; fills any remaining gaps)
			// See ISSUE-007 / BF-12 for the bug this ordering replaces.
			if (vmFull.count("ini-file")) {
				for (auto& ini : vmFull.at("ini-file").as<std::vector<std::string>>()) {
					if (!std::filesystem::exists(ini)) {
						LazuliLogger::getLogger().logError(ini + " does not seem to exist.");
						return ParseResults::invalidOpts;
					}
					storeIniFile(ini, iniOptions, vmFull);
					po::notify(vmFull);
				}
			}

			if (!vmFull.count("nodefault") && !vmFull.count("ini-file")) {
				std::filesystem::path recentIni = executableFilePath();
				recentIni = recentIni.parent_path() / "lazulirecent.ini";
				if (std::filesystem::exists(recentIni)) {
					storeIniFile(recentIni.string(), iniOptions, vmFull);
					po::notify(vmFull);
					LazuliLogger::getLogger().logMessage("Recent session loaded from " + recentIni.string());
				}
			}
			else if (vmFull.count("ini-file") && !vmFull.count("nodefault")) {
				// One-line breadcrumb so users can see that session-resume was bypassed
				// because of --ini-file (rather than wondering why a prior session's
				// las= entries didn't carry over).
				LazuliLogger::getLogger().logMessage("Skipping lazulirecent.ini (suppressed by --ini-file)");
			}

			if (!vmFull.count("nodefault")) {
				std::filesystem::path defaultini = executableFilePath();
				defaultini = defaultini.parent_path() / "lazulidefault.ini";
				if (std::filesystem::exists(defaultini)) {
					storeIniFile(defaultini.string(), iniOptions, vmFull);
					po::notify(vmFull);
					LazuliLogger::getLogger().logMessage("Defaults loaded from " + defaultini.string());
				}
			}


			if (vmFull.count("version")) {
				lazuliCout << "Lazuli v" LAZULI_BUILD_ID "\n";
				return ParseResults::helpPrinted;
			}
			if (vmFull.count("help") || !args.size()) {
				lazuliCout << "Lazuli v" LAZULI_BUILD_ID "\n\n" <<
					cmdOnlyOpts <<
					visibleOpts <<
					"\n";

				return ParseResults::helpPrinted;
			}
			if (vmFull.count("gui")) {
				return ParseResults::guiRequested;
			}
			if (vmFull.count("debug-run")) {
				_debugRun = vmFull.at("debug-run").as<bool>();
			}
			if (vmFull.count("debug-n")) {
				_debugN = vmFull.at("debug-n").as<int>();
			}
			if (vmFull.count("debug-w")) {
				_debugW = vmFull.at("debug-w").as<int>();
			}
			if (vmFull.count("check-units")) {
				_checkUnitsMode = true;
			}
			if (vmFull.count("block-size")) {
				coord_t size = vmFull.at("block-size").as<coord_t>();
				if (!std::isfinite(size) || size < 0) {
					LazuliLogger::getLogger().logError("--block-size must be a number of at least 0");
					return ParseResults::invalidOpts;
				}
				_blockSize = size;
			}
			if (vmFull.count("block-window")) {
				const std::string text = vmFull.at("block-window").as<std::string>();
				std::array<rowcol_t, 4> values{};
				std::stringstream ss(text);
				char c1 = 0, c2 = 0, c3 = 0;
				ss >> values[0] >> c1 >> values[1] >> c2 >> values[2] >> c3 >> values[3];
				if (ss.fail() || !ss.eof() || c1 != ',' || c2 != ',' || c3 != ',' ||
					values[0] < 0 || values[1] < 0 || values[2] <= 0 || values[3] <= 0) {
					LazuliLogger::getLogger().logError("Invalid --block-window '" + text + "': expected firstRow,firstCol,nRow,nCol");
					return ParseResults::invalidOpts;
				}
				_blockWindowSpec = values;
			}
		}
		catch (const po::error& e) {
			LazuliLogger& log = LazuliLogger::getLogger();
			std::stringstream ss;
			ss << "Error reading parameters: " << e.what();
			log.logError(ss.str());
			return ParseResults::invalidOpts;
		}
		importBoostAndUpdateUnits();
		return ParseResults::validOpts;
	}
	LazuliParameters::ParseResults LazuliParameters::parseIni(const std::string& path)
	{
		namespace po = boost::program_options;
		try {
			po::options_description visibleOpts;
			po::options_description hiddenOpts;
			for (Parameter* p : ParameterRegistrar::get()) {
				p->addToCmd(visibleOpts, hiddenOpts);
            }

			// Debug-run options must be accepted here too — the GUI's Save Parameters
			// writes debug-run/-n/-w to the saved ini, so Load Parameters must
			// recognise them or boost throws "unrecognised option".
			po::options_description debugOpts;
			debugOpts.add_options()
				("debug-run", po::value<bool>()->implicit_value(true), "")
				("debug-n", po::value<int>(), "")
				("debug-w", po::value<int>(), "")
				;

			po::options_description iniOptions;
			iniOptions
				.add(debugOpts)
				.add(visibleOpts)
				.add(hiddenOpts)
				;

			po::variables_map vmFull;
			storeIniFile(path, iniOptions, vmFull);
			po::notify(vmFull);

			if (vmFull.count("debug-run")) _debugRun = vmFull.at("debug-run").as<bool>();
			if (vmFull.count("debug-n"))   _debugN   = vmFull.at("debug-n").as<int>();
			if (vmFull.count("debug-w"))   _debugW   = vmFull.at("debug-w").as<int>();

			importBoostAndUpdateUnits();
			return ParseResults::validOpts;
		}
		catch (const po::error& e) {
			LazuliLogger& log = LazuliLogger::getLogger();
			std::stringstream ss;
			ss << e.what();
			log.logError(ss.str());
			return ParseResults::invalidOpts;
		}
	}
	std::ostream& LazuliParameters::writeOptions(std::ostream& out, ParamCategory cat) const
	{
		switch (cat) {
		case ParamCategory::computer:
			out << "#Computer-specific options\n";
			break;
		case ParamCategory::data:
			out << "#Data options\n";
			break;
		case ParamCategory::process:
			out << "#Processing options\n";
			break;
		}

		for (Parameter* p : ParameterRegistrar::get()) {
			if (cat == p->getCategory()) {
				p->printToIni(out);
			}
        }
		return out;
	}

	//these functions used to belong here but are going to be moved; until they find their forever home, I don't want to delete the implementation
	/*
	RunParameters::DataIssues RunParameters::checkForDataIssues() {
		LazuliLogger& log = LazuliLogger::getLogger();
		DataIssues out;

		_failedLas.clear();
		std::set<LasFileExtent> lasSet = iterateOverFileSpecifiers(_getRawParam<ParamName::las>().currentFileSpecifiers(),
			tryLasFile, CoordRef(), Unit());

		out.failedLas = _failedLas;

		for (auto& v : lasSet) {
			out.successfulLas.emplace_back(v.filename);
			size_t idx = out.successfulLas.size() - 1;

			//error checking here is more out of paranoia than an expectation of issues; all of these files opened successfully just a few lines earlier
			try {
				LasIO l{ v.filename };
				uint16_t year = l.header.FileCreationYear;
				CoordRef crs{ v.filename };
				out.byFileYear.try_emplace(year);
				out.byFileYear.at(year).insert(idx);
				out.byCrs.try_emplace(crs);
				out.byCrs.at(crs).insert(idx);
			}
			catch (InvalidLasFileException e) {
				out.byFileYear.try_emplace(0);
				out.byFileYear.at(0).insert(idx);
				out.byCrs.try_emplace(CoordRef());
				out.byCrs.at(CoordRef()).insert(idx);
			}
			catch (UnableToDeduceCRSException e) {
				out.byFileYear.try_emplace(0);
				out.byFileYear.at(0).insert(idx);
				out.byCrs.try_emplace(CoordRef());
				out.byCrs.at(CoordRef()).insert(idx);
			}
		}

		CoordRef demOver = _getRawParam<ParamName::demOverride>().crs();
		std::set<DemFileAlignment> demSet = iterateOverFileSpecifiers(_getRawParam<ParamName::dem>().currentFileSpecifiers(),
			tryDtmFile, demOver, demOver.getZUnits());
		size_t idx = -1;
		for (auto& d : demSet) {
			++idx;
			out.successfulDem.push_back(d.filename);
			out.demByCrs.try_emplace(d.align.crs());
			out.demByCrs.at(d.align.crs()).insert(idx);
		}

		_checkLasDemOverlap(out, lasSet, demSet);

		if (out.successfulLas.size()) {
			_checkSampleLas(out, out.successfulLas[0], demSet);
		}
		return out;
	}
	

	void RunParameters::_checkLasDemOverlap(DataIssues& di, const std::set<LasFileExtent>& las, const std::set<DemFileAlignment>& dem)
	{

		CoordRef outCrs = _getRawParam<ParamName::alignment>().getCurrentOutCrs();
		CoordRef lasOverCrs = _getRawParam<ParamName::lasOverride>().crs();
		CoordRef demOverCrs = _getRawParam<ParamName::demOverride>().crs();

		//If there are multiple las CRSes present, and some of them are undefined, trying to figure out the output alignment is nonsense
		if (lasOverCrs.isEmpty() && di.byCrs.size() > 1 && di.byCrs.contains(CoordRef())) {
			return;
		}
		if (las.size() == 0) {
			return;
		}
		if (dem.size() == 0) {
			return;
		}

		std::vector<Extent> lasExtents;
		for (auto& e : las) {
			lasExtents.push_back(e.ext);
			if (!lasOverCrs.isEmpty()) {
				lasExtents[lasExtents.size() - 1].defineCRS(lasOverCrs);
			}
		}

		std::vector<Extent> demExtents;
		for (auto& e : dem) {
			demExtents.push_back(e.align);
			if (!demOverCrs.isEmpty()) {
				demExtents[demExtents.size() - 1].defineCRS(demOverCrs);
			}
		}

		if (outCrs.isEmpty()) {
			outCrs = lasExtents[0].crs();
		}

		
		lasExtents[0] = QuadExtent(lasExtents[0], outCrs).outerExtent();
		Extent fullExtent = lasExtents[0];
		for (size_t i = 1; i < lasExtents.size(); ++i) {
			lasExtents[i] = QuadExtent(lasExtents[i], outCrs).outerExtent();
			fullExtent = extendExtent(fullExtent, lasExtents[i]);
		}
		coord_t cellsize = convertUnits(30, linearUnitPresets::meter, outCrs.getXYUnits());
		Alignment fullAlign = Alignment(fullExtent, 0, 0, cellsize, cellsize);
		Raster<bool> lasCovers{ fullAlign };
		Raster<bool> demCovers{ fullAlign };

		for (auto& e : lasExtents) {
			Extent projE = QuadExtent(e, lasCovers.crs()).outerExtent();
			for (auto& cell : fullAlign.cellsFromExtent(projE, SnapType::out)) {
				lasCovers[cell].value() = true;
			}
		}
		for (auto& e : demExtents) {
			Extent projE = QuadExtent(e, lasCovers.crs()).outerExtent();
			for (auto& cell : fullAlign.cellsFromExtent(projE, SnapType::out)) {
				demCovers[cell].value() = true;
			}
		}

		for (cell_t cell = 0; cell < fullAlign.ncell(); ++cell) {
			if (lasCovers[cell].value()) {
				di.cellsInLas++;
				if (demCovers[cell].value()) {
					di.cellsInDem++;
				}
			}
		}


		for (size_t i = 0; i < lasExtents.size(); ++i) {
			Extent& thisExtent = lasExtents[i];
			di.totalArea += (thisExtent.ymax() - thisExtent.ymin()) * (thisExtent.xmax() - thisExtent.xmin());
			for (size_t j = i + 1; j < lasExtents.size(); ++j) {
				Extent& compareExtent = lasExtents[j];
				if (thisExtent.overlaps(compareExtent)) {
					Extent cr = cropExtent(thisExtent, compareExtent);
					di.overlapArea += (cr.ymax() - cr.ymin()) * (cr.xmax() - cr.xmin());
				}
			}
		}
	}

	void RunParameters::_checkSampleLas(DataIssues& di, const std::string& filename, const std::set<DemFileAlignment>& demSet) {
		auto& filterParam = _getRawParam<ParamName::filters>();
		filterParam.prepareForRun();
		auto& filtersVec = filters();

		LasReader sampleLas{ filename };
		if (!lasCrsOverride().isEmpty()) {
			sampleLas.defineCRS(lasCrsOverride());
		}
		if (!lasUnitOverride().isUnknown()) {
			sampleLas.setZUnits(lasUnitOverride());
		}

		for (auto& filter : filtersVec) {
			sampleLas.addFilter(filter);
		}
		di.pointsInSample = sampleLas.nPoints();

		LidarPointVector pointsAfterFilters = sampleLas.getPoints(di.pointsInSample);
		di.pointsAfterFilters = pointsAfterFilters.size();
		di.pointsAfterDem = demAlgorithm()->normalizeToGround(pointsAfterFilters, sampleLas).points.size();

		pointsAfterFilters.clear();
		pointsAfterFilters.shrink_to_fit();

		filterParam.cleanAfterRun();
	}
	*/
}