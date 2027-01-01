#include"run_pch.hpp"
#include"PointMetricHandler.hpp"
#include"PointMetricCalculator.hpp"
#include"LazuliController.hpp"
#include"..\parameters\LazuliParameters.hpp"
#include"..\utils\VrtWriter.hpp"
#include"..\utils\DiagnosticGeopackage.hpp"
#include<iomanip>

namespace lazuli {

	HANDLER_REGISTER_DEFINITION(PointMetricHandler);

	thread_local PointMetricHandler::FileBuffers PointMetricHandler::_tlFile;

	namespace {
		const float legacyNoValue = std::numeric_limits<float>::quiet_NaN();

		// Index of a band name in a list; -1 if absent
		int bandIndex(const std::vector<std::string>& names, const std::string& name) {
			auto it = std::find(names.begin(), names.end(), name);
			return (it == names.end()) ? -1 : (int)(it - names.begin());
		}
	}

	void PointMetricHandler::reset()
	{
		*this = PointMetricHandler(_getter);
	}

	bool PointMetricHandler::doThisProduct()
	{
		bool isAnyGroupOn = _getter->doHeightMetrics() || _getter->doCoverMetrics()
			|| _getter->doIntensityPointMetrics() || _getter->doStratumMetrics();
		return _getter->doPointMetrics() && isAnyGroupOn;
	}

	std::string PointMetricHandler::name()
	{
		return "Point Metrics";
	}

	PointMetricHandler::PointMetricHandler(ParamGetter* p) : ProductHandler(p)
	{
		_getter = p;
	}

	std::filesystem::path PointMetricHandler::pointMetricDir() const
	{
		return parentDir() / "PointMetrics";
	}
	std::filesystem::path PointMetricHandler::heightMetricDir() const
	{
		return parentDir() / "HeightMetrics";
	}
	std::filesystem::path PointMetricHandler::stratumMetricDir() const
	{
		return parentDir() / "StratumMetrics";
	}
	std::filesystem::path PointMetricHandler::intensityMetricDir() const
	{
		return parentDir() / "IntensityMetrics";
	}

	std::filesystem::path PointMetricHandler::_returnTypeDir(const std::filesystem::path& base, ReturnType r) const
	{
		// with both return types, each gets its own subfolder; with one, files go in base
		bool isBoth = _getter->doAllReturnMetrics() && _getter->doFirstReturnMetrics();
		if (!isBoth) {
			return base;
		}
		return base / (r == ReturnType::ALL ? "AllReturns" : "FirstReturns");
	}

	int PointMetricHandler::_roundingMultiplier()
	{
		if (_getter->doExactHeights()) {
			return 0;
		}
		const LinearUnit& vertUnits = _getter->vertUnits();
		if (vertUnits.isConsistent(linearUnitPresets::meter)) {
			return fusionstats::roundingMultiplierMeters;
		}
		bool isFeet = vertUnits.isConsistent(linearUnitPresets::internationalFoot)
			|| vertUnits.isConsistent(linearUnitPresets::usSurveyFoot);
		if (isFeet) {
			return fusionstats::roundingMultiplierFeet;
		}
		LazuliLogger::getLogger().logWarning("Heights are not rounded: the vertical units are neither meters nor feet.");
		return 0;
	}

	void PointMetricHandler::prepareForRun()
	{
		// 1. clear outputs of a previous run, in both the current and the older layout
		tryRemove(pointMetricDir());
		tryRemove(heightMetricDir());
		tryRemove(stratumMetricDir());
		tryRemove(intensityMetricDir());

		// 2. run-wide calculator settings
		PointMetricCalculator::Settings settings;
		settings.canopyCutoff = _getter->canopyCutoff();
		settings.roundingMultiplier = _roundingMultiplier();
		for (coord_t stratumBreak : _getter->strataBreaks()) {
			settings.strataBreaks.push_back((double)stratumBreak);
		}
		settings.cellArea = _getter->metricAlign()->xres() * _getter->metricAlign()->yres();
		settings.doHtGroup = _getter->doHeightMetrics();
		settings.doCoverGroup = _getter->doCoverMetrics();
		settings.doIntensityGroup = _getter->doIntensityPointMetrics();
		settings.doStrataGroup = _getter->doStratumMetrics();
		PointMetricCalculator::setInfo(settings);

		// 3. how many LAS files cover each cell, so a cell is finished with its last file
		const GridWindow& window = _getter->metricWindow();
		const Alignment& fullAlign = *_getter->metricAlign();
		_nLaz = Raster<int>(window.align);
		for (const Extent& e : _getter->lasExtents()) {
			for (cell_t fullCell : CellIterator(fullAlign, metricCellExtent(e, fullAlign), SnapType::out)) {
				const cell_t cell = window.cellFromFullRowCol(fullAlign.rowFromCellUnsafe(fullCell), fullAlign.colFromCellUnsafe(fullCell));
				if (cell < 0) {
					continue; // belongs to another block
				}
				_nLaz[cell].has_value() = true;
				_nLaz[cell].value()++;
			}
		}

		// 4. shared grids for cells that span several files
		if (_getter->doAllReturnMetrics()) {
			_allReturnPMC = std::make_unique<Raster<PointMetricCalculator>>(window.align);
		}
		if (_getter->doFirstReturnMetrics()) {
			_firstReturnPMC = std::make_unique<Raster<PointMetricCalculator>>(window.align);
		}

		// 5. output rasters
		_initGroups();
		if (_getter->doLegacyMetricFiles()) {
			_initLegacyMetrics();
		}
	}

	void PointMetricHandler::_initGroups()
	{
		using pmc = PointMetricCalculator;
		const pmc::Settings& settings = pmc::settings();

		// 1. the groups that are on, with their file names and band names
		auto addGroup = [&](MetricGroup group, const std::string& fileStem, const std::vector<std::string>& bandNames) {
			GroupRasters g;
			g.group = group;
			g.fileStem = fileStem;
			g.bandNames = bandNames;
			_groups.push_back(std::move(g));
		};
		if (settings.doHtGroup) {
			addGroup(MetricGroup::HEIGHT, "ht_metrics", pmc::htBandNames());
		}
		if (settings.doCoverGroup) {
			addGroup(MetricGroup::COVER, "cover_metrics", pmc::coverBandNames());
		}
		if (settings.doIntensityGroup) {
			addGroup(MetricGroup::INTENSITY, "int_metrics", pmc::intensityBandNames());
		}
		if (settings.doStrataGroup) {
			addGroup(MetricGroup::STRATA, "strata_metrics", pmc::strataBandNames());
		}

		// 2. one multiband GeoTIFF per group and return type
		for (GroupRasters& g : _groups) {
			std::string fileName = g.fileStem + ".tif";
			if (_getter->doAllReturnMetrics()) {
				g.all = std::make_unique<MultiBandMetricRaster>();
				g.all->create(_returnTypeDir(pointMetricDir(), ReturnType::ALL) / fileName, _getter->metricWindow().align, g.bandNames);
			}
			if (_getter->doFirstReturnMetrics()) {
				g.first = std::make_unique<MultiBandMetricRaster>();
				g.first->create(_returnTypeDir(pointMetricDir(), ReturnType::FIRST) / fileName, _getter->metricWindow().align, g.bandNames);
			}
		}
	}

	void PointMetricHandler::_initLegacyMetrics()
	{
		using pmc = PointMetricCalculator;
		using oul = OutputUnitLabel;
		using Results = pmc::Results;
		const pmc::Settings& settings = pmc::settings();
		const std::vector<std::string> htNames = pmc::htBandNames();
		const std::vector<std::string> coverNames = pmc::coverBandNames();
		const std::vector<std::string> intNames = pmc::intensityBandNames();

		auto addLegacy = [&](const std::string& name, oul unit, LegacyFamily family, LegacyValueFunc value) {
			LegacyMetric m;
			m.name = name;
			m.unit = unit;
			m.family = family;
			m.value = std::move(value);
			_legacyMetrics.push_back(std::move(m));
		};

		// 1. height metrics: each old file takes the value of one ht_* or cover band
		if (settings.doHtGroup) {
			const std::vector<std::pair<std::string, std::string>> heightPairs = {
				{"Height_Mean", "ht_mean"}, {"Height_StdDev", "ht_stddev"},
				{"Height_P25", "ht_p25"}, {"Height_P50", "ht_p50"}, {"Height_P75", "ht_p75"}, {"Height_P95", "ht_p95"},
				{"Height_P05", "ht_p05"}, {"Height_P10", "ht_p10"}, {"Height_P20", "ht_p20"}, {"Height_P30", "ht_p30"},
				{"Height_P40", "ht_p40"}, {"Height_P60", "ht_p60"}, {"Height_P70", "ht_p70"}, {"Height_P80", "ht_p80"},
				{"Height_P90", "ht_p90"}, {"Height_P99", "ht_p99"},
			};
			for (const auto& [oldName, newName] : heightPairs) {
				int idx = bandIndex(htNames, newName);
				addLegacy(oldName, oul::Default, LegacyFamily::HEIGHT, [idx](const Results& r) { return r.ht[idx]; });
			}
			const std::vector<std::pair<std::string, std::string>> unitlessPairs = {
				{"Height_CanopyReliefRatio", "ht_crr"}, {"Height_Skewness", "ht_skewness"}, {"Height_Kurtosis", "ht_kurtosis"},
			};
			for (const auto& [oldName, newName] : unitlessPairs) {
				int idx = bandIndex(htNames, newName);
				addLegacy(oldName, oul::Unitless, LegacyFamily::HEIGHT, [idx](const Results& r) { return r.ht[idx]; });
			}
		}
		if (settings.doCoverGroup) {
			int coverIdx = bandIndex(coverNames, "canopy_cover");
			int aboveMeanIdx = bandIndex(coverNames, "allabovemean");
			int firstCountIdx = bandIndex(coverNames, "r1count");
			addLegacy("Height_CanopyCover", oul::Percent, LegacyFamily::HEIGHT, [coverIdx](const Results& r) { return r.cover[coverIdx]; });
			addLegacy("Height_CoverAboveMean", oul::Percent, LegacyFamily::HEIGHT, [aboveMeanIdx](const Results& r) { return r.cover[aboveMeanIdx]; });
			addLegacy("TotalReturnCount", oul::Unitless, LegacyFamily::HEIGHT, [firstCountIdx](const Results& r) {
				float totalCount = 0.f;
				for (int k = 0; k < 9; ++k) {
					totalCount += r.cover[firstCountIdx + k];
				}
				return totalCount;
				});
		}

		// 2. stratum metrics: StratumPercent is the stratum's proportion as a
		//    percent; StratumCover is the stratum's count as a percent of the
		//    returns in it and every lower stratum
		if (settings.doStrataGroup) {
			const std::vector<std::string>& strataNames = _getter->strataNames();
			const size_t valuesPerStratum = 7; // density, count, proportion, mean, stddev, min, max
			for (size_t s = 0; s < strataNames.size(); ++s) {
				size_t proportionIdx = s * valuesPerStratum + 2;
				addLegacy("StratumCover_" + strataNames[s], oul::Percent, LegacyFamily::STRATUM, [s, valuesPerStratum](const Results& r) {
					float countAtOrBelow = 0.f;
					for (size_t k = 0; k <= s; ++k) {
						countAtOrBelow += r.strata[k * valuesPerStratum + 1];
					}
					if (countAtOrBelow <= 0.f) {
						return legacyNoValue;
					}
					return r.strata[s * valuesPerStratum + 1] / countAtOrBelow * 100.f;
					});
				addLegacy("StratumPercent_" + strataNames[s], oul::Percent, LegacyFamily::STRATUM, [proportionIdx](const Results& r) {
					return r.strata[proportionIdx] * 100.f;
					});
			}
		}

		// 3. intensity metrics (all returns only, as before)
		if (settings.doIntensityGroup && _getter->doAllReturnMetrics()) {
			const std::vector<std::pair<std::string, std::string>> intensityPairs = {
				{"Intensity_Mean", "int_mean"}, {"Intensity_StdDev", "int_stddev"},
				{"Intensity_P05", "int_p05"}, {"Intensity_P10", "int_p10"}, {"Intensity_P20", "int_p20"},
				{"Intensity_P25", "int_p25"}, {"Intensity_P30", "int_p30"}, {"Intensity_P40", "int_p40"},
				{"Intensity_P50", "int_p50"}, {"Intensity_P60", "int_p60"}, {"Intensity_P70", "int_p70"},
				{"Intensity_P75", "int_p75"}, {"Intensity_P80", "int_p80"}, {"Intensity_P90", "int_p90"},
				{"Intensity_P95", "int_p95"}, {"Intensity_P99", "int_p99"},
			};
			for (const auto& [oldName, newName] : intensityPairs) {
				int idx = bandIndex(intNames, newName);
				addLegacy(oldName, oul::Unitless, LegacyFamily::INTENSITY, [idx](const Results& r) { return r.intensity[idx]; });
			}
		}

		// 4. the files, in the old folders
		for (LegacyMetric& m : _legacyMetrics) {
			std::filesystem::path allPath, firstPath;
			if (m.family == LegacyFamily::INTENSITY) {
				allPath = getFullFilename(intensityMetricDir(), m.name, m.unit);
			}
			else {
				std::filesystem::path base = (m.family == LegacyFamily::HEIGHT) ? heightMetricDir() : stratumMetricDir();
				if (_getter->doAllReturnMetrics()) {
					allPath = getFullFilename(_returnTypeDir(base, ReturnType::ALL), m.name, m.unit);
				}
				if (_getter->doFirstReturnMetrics()) {
					firstPath = getFullFilename(_returnTypeDir(base, ReturnType::FIRST), m.name, m.unit);
				}
			}
			m.rasters.create(allPath, firstPath, _getter->metricWindow().align);
		}

		LazuliLogger::getLogger().logMessage("Writing the older one-file-per-metric layout as well. "
			"Height_P15, P35, P45, P55, P65, and P85 have no FUSION2 counterpart and are not written.");
	}

	void PointMetricHandler::_ensureFileBuffers(const Extent& e, size_t index)
	{
		// The file index, not the extent, tells files apart: two files can have
		// the same extent, and a file that failed partway leaves its buffers behind.
		if (_tlFile.align && _tlFile.fileIndex == index) {
			return;
		}
		_tlFile = FileBuffers();
		const Alignment& metricAlign = *_getter->metricAlign();
		_tlFile.align = std::make_unique<Alignment>(cropAlignment(metricAlign, metricCellExtent(e, metricAlign), SnapType::out));
		size_t nCells = (size_t)_tlFile.align->ncell();
		if (_getter->doAllReturnMetrics()) {
			_tlFile.all = std::make_unique<FileCellAccumulator>(nCells);
		}
		if (_getter->doFirstReturnMetrics()) {
			_tlFile.first = std::make_unique<FileCellAccumulator>(nCells);
		}
		_tlFile.fileIndex = index;
	}

	template<bool ALL_RETURNS, bool FIRST_RETURNS>
	void PointMetricHandler::_assignPointsToCalculators(const std::span<LasPoint>& points)
	{
		// both accumulators number their cells the same way, so the cell is
		// found once per point
		const Alignment& align = *_tlFile.align;
		FileCellAccumulator* all = _tlFile.all.get();
		FileCellAccumulator* first = _tlFile.first.get();
		for (const LasPoint& p : points) {
			size_t cell = (size_t)align.cellFromXYUnsafe(p.x, p.y);
			if constexpr (ALL_RETURNS) {
				all->addPoint(cell, p);
			}
			if constexpr (FIRST_RETURNS) {
				if (p.returnNumber == 1) {
					first->addPoint(cell, p);
				}
			}
		}
	}

	void PointMetricHandler::handlePoints(const std::span<LasPoint>& points, const Extent& e, size_t index)
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		log.beginVerboseBenchmarkTimer("Assigning points to metric cells");
		_ensureFileBuffers(e, index);
		if (_getter->doFirstReturnMetrics() && _getter->doAllReturnMetrics()) {
			_assignPointsToCalculators<true, true>(points);
		}
		else if (_getter->doAllReturnMetrics()) {
			_assignPointsToCalculators<true, false>(points);
		}
		else if (_getter->doFirstReturnMetrics()) {
			_assignPointsToCalculators<false, true>(points);
		}
		log.pauseVerboseBenchmarkTimer("Assigning points to metric cells");
	}

	void PointMetricHandler::_finishSharedCell(cell_t cell, PointMetricCalculator& pmc, ReturnType r)
	{
		// a cell with no returns is left as NoData in every band
		if (!pmc.hasPoints()) {
			return;
		}
		thread_local PointMetricCalculator::Results results;
		pmc.computeResults(results);
		pmc.cleanUp();
		_queueResults(cell, results, r);
	}

	void PointMetricHandler::_queueResults(cell_t cell, const PointMetricCalculator::Results& results, ReturnType r)
	{
		// 1. each group's bands
		for (GroupRasters& g : _groups) {
			MultiBandMetricRaster* raster = g.get(r);
			if (!raster) {
				continue;
			}
			if (g.group == MetricGroup::HEIGHT) {
				raster->accumulateCell(cell, results.ht);
			}
			else if (g.group == MetricGroup::COVER) {
				raster->accumulateCell(cell, results.cover);
			}
			else if (g.group == MetricGroup::INTENSITY) {
				raster->accumulateCell(cell, results.intensity);
			}
			else {
				raster->accumulateCell(cell, results.strata);
			}
		}

		// 2. the older one-file-per-metric layout
		for (LegacyMetric& m : _legacyMetrics) {
			TiledMetricRaster* raster = m.rasters.get(r);
			if (!raster) {
				continue;
			}
			float value = m.value(results);
			if (!std::isnan(value)) {
				raster->accumulateCell(cell, value);
			}
		}
	}

	void PointMetricHandler::finishLasFile(const Extent& e, size_t index)
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		log.endVerboseBenchmarkTimer("Assigning points to metric cells");

		log.beginVerboseBenchmarkTimer("Calculating point metrics");

		auto phaseStart = std::chrono::steady_clock::now();
		auto secondsSincePhaseStart = [&]() {
			auto now = std::chrono::steady_clock::now();
			double seconds = std::chrono::duration<double>(now - phaseStart).count();
			phaseStart = now;
			return seconds;
		};

		// 1. this file's buffers; empty ones if none of its points reached this handler
		_ensureFileBuffers(e, index);
		FileBuffers file = std::move(_tlFile);
		_tlFile = FileBuffers();
		std::vector<ReturnType> returnTypes;
		for (ReturnType r : { ReturnType::ALL, ReturnType::FIRST }) {
			if (file.get(r)) {
				file.get(r)->finishAdding();
				returnTypes.push_back(r);
			}
		}
		const GridWindow& window = _getter->metricWindow();
		const Alignment& fullAlign = *_getter->metricAlign();
		const rowcol_t rowOffset = fullAlign.rowFromYUnsafe(file.align->yFromRowUnsafe(0));
		const rowcol_t colOffset = fullAlign.colFromXUnsafe(file.align->xFromColUnsafe(0));

		// 2. Go through the file's cells. When this is the last file a cell was
		//    waiting for, compute the cell now. No other thread uses the cell
		//    after that, so the lock is held only while taking what earlier
		//    files left. Other cells are set aside for step 3.
		std::vector<cell_t> waitingCells;       // cell numbers in the window
		std::vector<size_t> waitingFileCells;   // the same cells numbered within the file
		thread_local PointMetricCalculator::Results results;
		for (cell_t fullCell : CellIterator(fullAlign, metricCellExtent(e, fullAlign), SnapType::out)) {
			const rowcol_t fullRow = fullAlign.rowFromCellUnsafe(fullCell);
			const rowcol_t fullCol = fullAlign.colFromCellUnsafe(fullCell);
			const cell_t cell = window.cellFromFullRowCol(fullRow, fullCol);
			if (cell < 0) {
				continue; // belongs to another block
			}
			const rowcol_t fileRow = fullRow - rowOffset;
			const rowcol_t fileCol = fullCol - colOffset;
			const bool isInFile = fileRow >= 0 && fileCol >= 0 && fileRow < file.align->nrow() && fileCol < file.align->ncol();
			if (!isInFile) {
				throw std::runtime_error("Point metrics: a cell of the file's extent is outside its buffer");
			}
			const size_t fileCell = (size_t)file.align->cellFromRowColUnsafe(fileRow, fileCol);

			// A. take the earlier files' part, if no other file is still to come
			std::array<PointMetricCalculator, 2> earlier; // by position in returnTypes
			{
				std::scoped_lock lock{ _getter->cellMutex(cell) };
				auto filesToCome = _nLaz.atCellUnsafe(cell);
				if (filesToCome.value() > 1) {
					waitingCells.push_back(cell);
					waitingFileCells.push_back(fileCell);
					continue;
				}
				filesToCome.value()--;
				for (size_t i = 0; i < returnTypes.size(); ++i) {
					earlier[i] = std::move(_sharedGrid(returnTypes[i])->atCellUnsafe(cell).value());
				}
			}

			// B. compute the cell
			for (size_t i = 0; i < returnTypes.size(); ++i) {
				FileCellAccumulator& fileReturns = *file.get(returnTypes[i]);
				if (earlier[i].hasPoints()) {
					PointMetricCalculator filePart = fileReturns.extractCell(fileCell);
					earlier[i].merge(filePart);
					_finishSharedCell(cell, earlier[i], returnTypes[i]);
				}
				else if (fileReturns.hasPoints(fileCell)) {
					fileReturns.computeResults(fileCell, results);
					_queueResults(cell, results, returnTypes[i]);
				}
			}
		}
		const double secondsComputing = secondsSincePhaseStart();

		// 3. Copy this file's part of the cells that were set aside, freeing its
		//    batches along the way.
		std::array<std::vector<PointMetricCalculator>, 2> fileParts; // by position in returnTypes
		for (size_t i = 0; i < returnTypes.size(); ++i) {
			fileParts[i] = file.get(returnTypes[i])->extractCellsAndRelease(waitingFileCells);
		}
		file = FileBuffers();

		// 4. Hand each part to the shared grid. If every other file has finished
		//    with the cell in the meantime, compute it here.
		for (size_t k = 0; k < waitingCells.size(); ++k) {
			const cell_t cell = waitingCells[k];
			std::array<PointMetricCalculator, 2> complete;
			{
				std::scoped_lock lock{ _getter->cellMutex(cell) };
				const int filesToCome = --_nLaz.atCellUnsafe(cell).value();
				for (size_t i = 0; i < returnTypes.size(); ++i) {
					PointMetricCalculator& shared = _sharedGrid(returnTypes[i])->atCellUnsafe(cell).value();
					shared.merge(fileParts[i][k]);
					if (filesToCome == 0) {
						complete[i] = std::move(shared);
					}
				}
			}
			for (size_t i = 0; i < returnTypes.size(); ++i) {
				_finishSharedCell(cell, complete[i], returnTypes[i]);
			}
		}
		const double secondsSharing = secondsSincePhaseStart();

		// write the queued cells of every output raster
		for (GroupRasters& g : _groups) {
			if (g.all) {
				g.all->flushPending();
			}
			if (g.first) {
				g.first->flushPending();
			}
		}
		for (LegacyMetric& m : _legacyMetrics) {
			for (ReturnType r : { ReturnType::ALL, ReturnType::FIRST }) {
				TiledMetricRaster* raster = m.rasters.get(r);
				if (raster) {
					raster->flushPending();
				}
			}
		}
		log.endVerboseBenchmarkTimer("Calculating point metrics");

		std::ostringstream timing;
		timing << "[verbose] Point metrics, file " << index << ": seconds computing " << secondsComputing
			<< ", passing on cells with files still to come " << secondsSharing << ", writing " << secondsSincePhaseStart();
		log.logVerbose(timing.str());
	}

	void PointMetricHandler::skipLasFile(const Extent& e, size_t index)
	{
		// drop anything read before the file failed, then finish it as an empty file
		_tlFile = FileBuffers();
		finishLasFile(e, index);
	}

	void PointMetricHandler::handleDem(const Raster<coord_t>& dem, size_t index)
	{
	}

	void PointMetricHandler::handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile) {}

	void PointMetricHandler::cleanup()
	{
		// 1. record the outputs in the diagnostic geopackage
		std::string returnTypes;
		if (_getter->doAllReturnMetrics() && _getter->doFirstReturnMetrics()) {
			returnTypes = "all,first";
		}
		else if (_getter->doAllReturnMetrics()) {
			returnTypes = "all";
		}
		else if (_getter->doFirstReturnMetrics()) {
			returnTypes = "first";
		}
		DiagnosticGeopackage::get().addPointMetricsEntry(pointMetricDir(), returnTypes);

		// 2. close (and compress) every raster
		for (GroupRasters& g : _groups) {
			if (g.all) {
				g.all->close();
			}
			if (g.first) {
				g.first->close();
			}
		}
		for (LegacyMetric& m : _legacyMetrics) {
			m.rasters.close();
		}

		// 3. VRTs stacking the older layout's files, as that layout had them
		if (!_legacyMetrics.empty()) {
			_writeLegacyVrts();
		}

		_groups.clear();
		_legacyMetrics.clear();
	}

	void PointMetricHandler::_writeLegacyVrts()
	{
		namespace fs = std::filesystem;
		using Band = std::pair<std::string, fs::path>;

		// 1. the bands of one family, in one folder
		auto familyBands = [&](LegacyFamily family, const fs::path& dir, const std::string& namePrefix) {
			std::vector<Band> bands;
			for (const LegacyMetric& m : _legacyMetrics) {
				bool isInFamily = m.family == family && m.name.rfind(namePrefix, 0) == 0;
				if (isInFamily) {
					bands.emplace_back(m.name, getFullFilename(dir, m.name, m.unit));
				}
			}
			return bands;
		};

		// 2. height metrics and the two stratum families, per return type
		const std::array<std::string, 3> heightRgb = { "Height_P95", "Height_StdDev", "Height_CanopyCover" };
		for (ReturnType r : { ReturnType::ALL, ReturnType::FIRST }) {
			bool isOn = (r == ReturnType::ALL) ? _getter->doAllReturnMetrics() : _getter->doFirstReturnMetrics();
			if (!isOn) {
				continue;
			}
			fs::path heightDir = _returnTypeDir(heightMetricDir(), r);
			std::vector<Band> heightBands = familyBands(LegacyFamily::HEIGHT, heightDir, "");
			if (!heightBands.empty()) {
				VrtWriter::writeMultibandVrt(heightDir / "HeightMetrics.vrt", heightBands, heightRgb);
			}
			fs::path stratumDir = _returnTypeDir(stratumMetricDir(), r);
			for (const std::string& family : { std::string("StratumCover"), std::string("StratumPercent") }) {
				std::vector<Band> stratumBands = familyBands(LegacyFamily::STRATUM, stratumDir, family + "_");
				if (!stratumBands.empty()) {
					VrtWriter::writeMultibandVrt(stratumDir / (family + ".vrt"), stratumBands);
				}
			}
		}

		// 3. intensity metrics
		std::vector<Band> intensityBands = familyBands(LegacyFamily::INTENSITY, intensityMetricDir(), "");
		if (!intensityBands.empty()) {
			const std::array<std::string, 3> intensityRgb = { "Intensity_StdDev", "Intensity_P95", "Intensity_P30" };
			VrtWriter::writeMultibandVrt(intensityMetricDir() / "IntensityMetrics.vrt", intensityBands, intensityRgb);
		}
	}

	void PointMetricHandler::describeInPdf(MetadataPdf& pdf)
	{
		using pmc = PointMetricCalculator;
		const pmc::Settings& settings = pmc::settings();

		pdf.newPage();
		pdf.writePageTitle("Point Metrics");

		// 1. overview: which returns, which folders
		std::stringstream overview;
		overview << "The PointMetrics folder holds the point metrics of FUSION2 gridmetrics, computed with the same "
			"formulas and band names. Each group of metrics is one multiband GeoTIFF; each band's name "
			"(for example ht_p95) is stored as its band description. Canopy returns are returns at least "
			<< pdf.numberWithUnits(settings.canopyCutoff, _getter->unitSingular(), _getter->unitPlural())
			<< " above the ground. ";
		if (_getter->doAllReturnMetrics() && _getter->doFirstReturnMetrics()) {
			overview << "Each group was computed twice: from all returns (PointMetrics/AllReturns) and from first "
				"returns only (PointMetrics/FirstReturns).";
		}
		else if (_getter->doAllReturnMetrics()) {
			overview << "The metrics were computed from all returns.";
		}
		else {
			overview << "The metrics were computed from first returns only.";
		}
		pdf.writeTextBlockWithWrap(overview.str());

		// 2. height rounding
		std::stringstream rounding;
		if (settings.roundingMultiplier > 0) {
			rounding << "Before the height metrics were computed, each canopy height was moved to the middle of its "
				<< (settings.roundingMultiplier == fusionstats::roundingMultiplierMeters ? "2 cm" : "1/16 ft")
				<< " step, as FUSION2 does by default. No height moved by more than 1 cm. Cover, counts, and strata "
				"compare unrounded heights.";
		}
		else {
			rounding << "Height metrics were computed from unrounded heights.";
		}
		pdf.writeTextBlockWithWrap(rounding.str());

		// 3. the groups
		if (settings.doHtGroup) {
			pdf.writeSubsectionTitle("ht_metrics.tif");
			pdf.writeTextBlockWithWrap("40 bands of statistics of canopy return heights: ht_min, ht_max, ht_mean, "
				"ht_stddev, ht_variance, ht_cv, ht_skewness, ht_kurtosis, ht_crr (canopy relief ratio), ht_mode, "
				"ht_median, ht_iqr, the percentiles ht_p01 to ht_p99, ht_aad (average absolute deviation from the mean), "
				"ht_mad_median, ht_mad_mode, the L-moments ht_l1 to ht_l4 and their ratios ht_l_cv, ht_l_skewness, "
				"ht_l_kurtosis, ht_quadratic_mean, ht_cubic_mean, and ht_profile_area. The standard deviation, "
				"variance, skewness, and kurtosis use an n - 1 divisor. Percentiles interpolate between the two "
				"nearest heights. The mode is the middle of the most common 0.5-unit bin. A cell with returns but "
				"no canopy returns has 0 in every band.");
		}
		if (settings.doCoverGroup) {
			pdf.writeSubsectionTitle("cover_metrics.tif");
			pdf.writeTextBlockWithWrap("17 bands: canopy_cover (percent of returns that are canopy returns), "
				"point_density (returns per unit area), r1count to r9count (returns by return number; r9count "
				"also holds return numbers 0 and above 9), allcover and afcover (canopy returns as a percent of all "
				"returns and of first returns), and allabovemean, allabovemode, afabovemean, afabovemode (canopy "
				"returns above the cell's mean or mode height, as a percent of all or of first returns).");
		}
		if (settings.doIntensityGroup) {
			pdf.writeSubsectionTitle("int_metrics.tif");
			pdf.writeTextBlockWithWrap("39 bands of the same statistics as ht_metrics, computed on the intensity "
				"of canopy returns (int_min to int_cubic_mean). Intensities are not rounded.");
		}
		if (settings.doStrataGroup) {
			pdf.writeSubsectionTitle("strata_metrics.tif");
			std::stringstream strata;
			strata << "For each height stratum NN (00 is the lowest), density_stratum_NN (returns per unit area) and "
				"stratum_NN_count, _proportion (a fraction of all returns), _mean, _stddev, _min, and _max of "
				"the heights in the stratum. ";
			if (settings.doIntensityStrata) {
				strata << "Then, for the same height strata, intstratum_NN_count, _proportion, _mean, _stddev, _min, "
					"and _max of the intensities of the returns in the stratum. ";
			}
			strata << "Strata include every return. The strata of this run are: ";
			const std::vector<std::string>& strataNames = _getter->strataNames();
			for (size_t s = 0; s < strataNames.size(); ++s) {
				strata << (s ? ", " : "") << std::setw(2) << std::setfill('0') << s << " " << strataNames[s];
			}
			strata << ".";
			pdf.writeTextBlockWithWrap(strata.str());
		}

		// 4. the older layout
		if (_getter->doLegacyMetricFiles()) {
			pdf.writeSubsectionTitle("Older file layout");
			pdf.writeTextBlockWithWrap("The HeightMetrics, StratumMetrics, and IntensityMetrics folders hold one "
				"file per metric under the names used by earlier Lazuli versions, for scripts that read them. Their "
				"values come from the bands above, so they follow the same formulas.");
		}
	}

	void PointMetricHandler::TwoRasters::create(const std::filesystem::path& allPath,
		const std::filesystem::path& firstPath, const Alignment& align)
	{
		if (!allPath.empty()) {
			all.emplace();
			all->create(allPath, align);
		}
		if (!firstPath.empty()) {
			first.emplace();
			first->create(firstPath, align);
		}
	}

	TiledMetricRaster* PointMetricHandler::TwoRasters::get(ReturnType r)
	{
		if (r == ReturnType::ALL) {
			return all.has_value() ? &all.value() : nullptr;
		}
		return first.has_value() ? &first.value() : nullptr;
	}

	void PointMetricHandler::TwoRasters::close()
	{
		if (all.has_value()) {
			all->close();
		}
		if (first.has_value()) {
			first->close();
		}
	}
}
