#include"run_pch.hpp"
#include"CsmHandler.hpp"
#include"LazuliController.hpp"
#include"..\parameters\LazuliParameters.hpp"
#include"..\utils\DiagnosticGeopackage.hpp"

namespace lazuli {

	HANDLER_REGISTER_DEFINITION(CsmHandler);
	void CsmHandler::reset()
	{
		_csmMetrics.clear();
		_csmGenerators.clear();
		_tileToLasIndex.clear();
		std::lock_guard<std::mutex> lock(_csmCacheMutex);
		_csmCache.clear();
		_csmCacheLru.clear();
	}

	bool CsmHandler::doThisProduct()
	{
		return _getter->doCsm();
	}

	std::string CsmHandler::name()
	{
		return "CSM";
	}

	CsmHandler::CsmHandler(ParamGetter* p) : ProductHandler(p)
	{
		_getter = p;
	}
	void CsmHandler::prepareForRun()
	{

		tryRemove(csmDir());
		tryRemove(csmTempDir());
		tryRemove(csmMetricDir());

		if (_getter->doCsm()) {
			_buildTileLasIndex(); // pre-compute tile→LAS overlap index (3A)
		}

		if (!_getter->doCsmMetrics()) {
			return;
		}
		_initMetrics();
	}

	std::shared_ptr<Raster<csm_t>> CsmHandler::_getCachedCsm(size_t lasIdx, const std::filesystem::path& filename) const
	{
		std::lock_guard<std::mutex> lock(_csmCacheMutex);

		auto it = _csmCache.find(lasIdx);
		if (it != _csmCache.end()) {
			// Move to front (most recently used)
			_csmCacheLru.splice(_csmCacheLru.begin(), _csmCacheLru, it->second.first);
			return it->second.second;
		}

		// Cache miss — load from disk
		std::shared_ptr<Raster<csm_t>> raster;
		try {
			raster = std::make_shared<Raster<csm_t>>(filename.string());
		}
		catch (...) {
			return nullptr;
		}

		// 2A/BF-03: temp CSM files round-trip through GeoTIFF, which produces a slightly
		// different WKT than the in-memory output CRS even when both describe the same
		// projection (the difference is most visible when Cat 22 has altered the horizontal
		// linear unit). Without this overwrite, downstream overlaps()/cropRaster()/overlay()
		// throw CRSMismatchException because Extent::overlaps does a strict isConsistentHoriz
		// check. The canonical CRS for temp CSMs is csmAlign()'s, which is the same one used
		// to write them; force it here so all consumers see a single CRS object.
		raster->defineCRS(_getter->csmAlign()->crs());

		// Evict LRU entry if at capacity
		if (_csmCacheLru.size() >= _csmCacheCapacity) {
			size_t evict = _csmCacheLru.back();
			_csmCacheLru.pop_back();
			_csmCache.erase(evict);
		}

		_csmCacheLru.push_front(lasIdx);
		_csmCache[lasIdx] = { _csmCacheLru.begin(), raster };
		return raster;
	}

	void CsmHandler::_buildTileLasIndex()
	{
		const std::vector<Extent>& lasExtents = _getter->lasExtents();
		std::shared_ptr<Raster<bool>> layout = _getter->layout();
		std::shared_ptr<Alignment> csmAlign = _getter->csmAlign();

		coord_t bufferAmount = std::max(_getter->metricAlign()->xres(), _getter->metricAlign()->yres()) * 1.5;
		// 2B: convert using csmAlign CRS since the buffer is applied to csmAlign tiles
		bufferAmount = linearUnitPresets::meter.convertOneToThis(bufferAmount,
			_getter->csmAlign()->crs().getXYLinearUnits().value_or(linearUnitPresets::unknownLinear));

		for (cell_t tile : CellIterator(*layout)) {
			if (!layout->atCellUnsafe(tile).has_value()) { continue; }
			Raster<csm_t> buffered = getEmptyRasterFromTile<csm_t>(tile, *csmAlign, bufferAmount);

			std::vector<size_t> overlapping;
			for (size_t i = 0; i < lasExtents.size(); ++i) {
				Extent thisext = lasExtents[i];
				// WKT round-trip through GeoTIFF produces slight WKT differences for the same projection,
				// causing isConsistent() false negatives. Blank CRS so the overlap check passes.
				// Genuine EPSG mismatches are warned in LasFileParameter::prepareForRun() (2C).
				thisext.defineCRS(CoordRef());
				if (thisext.overlaps(buffered)) {
					overlapping.push_back(i);
				}
			}
			if (!overlapping.empty()) {
				_tileToLasIndex[tile] = std::move(overlapping);
			}
		}
	}
	void CsmHandler::handlePoints(const std::span<LasPoint>& points, const Extent& e, size_t index)
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		log.beginVerboseBenchmarkTimer("Assign points to CSM cells");

		if (!_csmGenerators.contains(index)) {
			Alignment thisAlign = cropAlignment(*_getter->csmAlign(), e, SnapType::out);
			_csmGenerators.emplace(index, _getter->csmAlgorithm()->getCsmMaker(thisAlign));
		}
		_csmGenerators[index]->addPoints(points);
		
		log.pauseVerboseBenchmarkTimer("Assign points to CSM cells");
	}
	void CsmHandler::finishLasFile(const Extent& e, size_t index)
	{
		LazuliLogger::getLogger().endVerboseBenchmarkTimer("Assign points to CSM cells");
		writeRasterLogErrors(getFullTempFilename(csmTempDir(), _csmBaseName, OutputUnitLabel::Default, index), *_csmGenerators[index]->currentCsm());
		_csmGenerators.erase(index);
	}
	void CsmHandler::handleDem(const Raster<coord_t>& dem, size_t index)
	{
	}
	void CsmHandler::handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile)
	{
		LazuliLogger& log = LazuliLogger::getLogger();

		Extent cropExt = _getter->layout()->extentFromCell(tile); //unbuffered extent

		log.beginVerboseBenchmarkTimer("Calculate canopy metrics");

		// Pre-compute the output region in global metricAlign for this tile (3E)
		Alignment cropAligned = cropAlignment(*_getter->metricAlign(), cropExt, SnapType::near);
		int regionXoff = (int)_getter->metricAlign()->colFromXUnsafe(cropAligned.xFromCell(0));
		int regionYoff = (int)_getter->metricAlign()->rowFromYUnsafe(cropAligned.yFromCell(0));
		int regionXsize = (int)cropAligned.ncol();
		int regionYsize = (int)cropAligned.nrow();

		const float nodata_val = std::numeric_limits<float>::lowest();

		for (CSMMetricRaster& metric : _csmMetrics) {
			Raster<metric_t> tileMetric = aggregate<metric_t, csm_t>(bufferedCsm, cropAlignment(*_getter->metricAlign(), bufferedCsm, SnapType::out), metric.fun);

			// Build tile buffer then write in one RasterIO call instead of per-cell writes
			std::vector<float> buf(regionXsize * regionYsize, nodata_val);
			for (cell_t overCell : CellIterator(tileMetric, cropExt, SnapType::near)) {
				if (!tileMetric[overCell].has_value()) { continue; }
				coord_t x = tileMetric.xFromCell(overCell);
				coord_t y = tileMetric.yFromCell(overCell);
				int col = (int)cropAligned.colFromXUnsafe(x);
				int row = (int)cropAligned.rowFromYUnsafe(y);
				buf[row * regionXsize + col] = (float)tileMetric[overCell].value();
			}
			metric.raster.writeRegion(regionXoff, regionYoff, regionXsize, regionYsize, buf.data());
		}
		log.endVerboseBenchmarkTimer("Calculate canopy metrics");

		log.beginVerboseBenchmarkTimer("Write CSM tiles");
		Raster<csm_t> unbuffered = cropRaster(bufferedCsm, cropExt, SnapType::near);

		auto csmTilePath = getFullTileFilename(csmDir(), _csmBaseName, OutputUnitLabel::Default, tile);
		writeRasterLogErrors(csmTilePath, unbuffered);
		DiagnosticGeopackage::get().addCsmTile(
			static_cast<size_t>(tile), csmTilePath,
			unbuffered.xres(), unbuffered.yres(),
			unbuffered.hasAnyValue(), "", "");
		log.endVerboseBenchmarkTimer("Write CSM tiles");
	}
	void CsmHandler::cleanup()
	{
		tryRemove(csmTempDir());
		deleteTempDirIfEmpty();

		for (CSMMetricRaster& metric : _csmMetrics) {
			metric.raster.close();
		}
		_csmMetrics.clear();
	}

	void CsmHandler::describeInPdf(MetadataPdf& pdf)
	{
		pdf.newPage();
		pdf.writePageTitle("Canopy Surface Model");
		pdf.writeSubsectionTitle("Overall Description");
		
		std::stringstream overall;
		overall << "A canopy surface model (CSM) is a raster product representing Lazuli' best guess at the height of the canopy "
			"at each point in the area. ";
		overall << "The CSM files can be found in the CanopySurfaceModel directory. They have names like ";
		overall << getFullTileFilename("", _csmBaseName, OutputUnitLabel::Default, 0, "tif") << ". ";
		
		int nTiles = 0;
		for (cell_t cell = 0; cell < _getter->layout()->ncell(); ++cell) {
			if (_getter->layout()->atCellUnsafe(cell).has_value()) {
				nTiles++;
				if (nTiles > 1) {
					break;
				}
			}
		}
		if (nTiles > 1) {
			overall << "To avoid unusably large files, the CSM has been split into tiles. "
				"The filename indicates the column and row of each tile. The location of each tile is contained in the "
				"TileLayout.shp file in the Layout directory.";
		}
		pdf.writeTextBlockWithWrap(overall.str());
		pdf.blankLine();
		
		std::stringstream cellAndUnits;
		cellAndUnits << "The cellsize of the CSM is " <<
			pdf.numberWithUnits(
				_getter->outUnits().convertOneToThis(_getter->csmAlign()->xres(),
					_getter->csmAlign()->crs().getXYLinearUnits()),
				_getter->unitSingular(), _getter->unitPlural()) << ". ";
		cellAndUnits << "The values of the rasters are in " << pdf.strToLower(_getter->unitPlural()) << ".";

		_getter->csmAlgorithm()->describeInPdf(pdf, _getter);
		_getter->csmPostProcessAlgorithm()->describeInPdf(pdf, _getter);

		if (!_getter->doCsmMetrics()) {
			return;
		}
		pdf.newPage();
		pdf.writePageTitle("Canopy Metrics");
		pdf.writeTextBlockWithWrap("The metrics in the CanopyMetrics directory are "
			"derived products from the canopy surface model. Each one is calculated by applying a summary statistic to "
			"the canopy pixels contained in the larger metric pixel.");

		for (auto& metric : _csmMetrics) {
			pdf.writeSubsectionTitle(getFullFilename("", metric.name, metric.unit).string());
			std::stringstream desc;
			desc << metric.pdfDesc << " ";
			switch (metric.unit) {
			case OutputUnitLabel::Default:
				desc << "The units are " << pdf.strToLower(_getter->unitPlural()) << ".";
				break;
			case OutputUnitLabel::Percent:
				desc << "The units are percent.";
				break;
			case OutputUnitLabel::Unitless:
				desc << "This metric is unitless.";
				break;
			}
			pdf.writeTextBlockWithWrap(desc.str());
		}
	}

	Raster<csm_t> CsmHandler::getBufferedCsm(cell_t tile) const
	{
		if (!_getter->doCsm()) {
			return Raster<csm_t>();
		}

		LazuliLogger& log = LazuliLogger::getLogger();
		log.beginVerboseBenchmarkTimer("Mosaic temporary CSM files");

		std::shared_ptr<Alignment> layout = _getter->layout();
		std::shared_ptr<Alignment> csmAlign = _getter->csmAlign();

		Extent thistile = layout->extentFromCell(tile);

		coord_t bufferAmount = std::max(_getter->metricAlign()->xres(), _getter->metricAlign()->yres()) * 1.5;
		// 2B: convert using csmAlign CRS since the buffer is applied to csmAlign tiles
		bufferAmount = linearUnitPresets::meter.convertOneToThis(bufferAmount,
			_getter->csmAlign()->crs().getXYLinearUnits().value_or(linearUnitPresets::unknownLinear));

		Raster<csm_t> bufferedCsm = getEmptyRasterFromTile<csm_t>(tile, *csmAlign, bufferAmount);

		Extent extentWithData;
		bool extentInit = false;

		// Use pre-built spatial index if available; fall back to full scan (3A)
		const std::vector<Extent>& lasExtents = _getter->lasExtents();
		const auto indexIt = _tileToLasIndex.find(tile);
		const bool hasIndex = indexIt != _tileToLasIndex.end();

		auto processLas = [&](size_t i) {
			Extent thisext = lasExtents[i]; //intentional copy

			// 2A: WKT round-trip through GeoTIFF produces slight WKT differences for the same projection,
			// causing isConsistent() false negatives. Blank CRS so the overlap check passes.
			// Genuine EPSG mismatches are caught in LasFileParameter::prepareForRun() (2C).
			thisext.defineCRS(CoordRef());

			if (!thisext.overlaps(bufferedCsm)) {
				return;
			}
			thisext = cropExtent(thisext, bufferedCsm);
			std::filesystem::path filename = getFullTempFilename(csmTempDir(), _csmBaseName, OutputUnitLabel::Default, i);
			// Use LRU cache to avoid re-opening temp CSM files from disk (3B)
			std::shared_ptr<Raster<csm_t>> cachedCsm = _getCachedCsm(i, filename);
			if (!cachedCsm) {
				return;
			}
			// _getCachedCsm normalizes the CRS to csmAlign()'s on first load, so the CRS
			// matches bufferedCsm.crs() and overlaps()/cropRaster() do not throw.
			if (!cachedCsm->overlaps(bufferedCsm)) {
				return;
			}
			Raster<csm_t> thisCsm = cropRaster(*cachedCsm, bufferedCsm, SnapType::out);

			if (!extentInit) {
				extentWithData = thisCsm;
				extentInit = true;
			}
			else {
				extentWithData = extendExtent(extentWithData, thisCsm);
			}

			// Same WKT round-trip workaround: temp CSM files are always written in output CRS.
			thisCsm.defineCRS(bufferedCsm.crs());
			auto overlayFunc = [&](csm_t a, csm_t b) {
				return _getter->csmAlgorithm()->combineCells(a, b);
			};
			bufferedCsm.overlay(thisCsm, overlayFunc);
		};

		// Dispatch using spatial index if built; otherwise full scan
		if (hasIndex) {
			for (size_t i : indexIt->second) { processLas(i); }
		} else {
			for (size_t i = 0; i < lasExtents.size(); ++i) { processLas(i); }
		}

		if (!bufferedCsm.hasAnyValue()) {
			log.endVerboseBenchmarkTimer("Mosaic temporary CSM files");
			return Raster<csm_t>();
		}

		bufferedCsm = cropRaster(bufferedCsm, extentWithData, SnapType::out);

		bufferedCsm = _getter->csmPostProcessAlgorithm()->postProcess(bufferedCsm);

		log.endVerboseBenchmarkTimer("Mosaic temporary CSM files");
		return bufferedCsm;
	}
	std::filesystem::path CsmHandler::csmTempDir() const
	{
		return tempDir() / "CSM";
	}
	std::filesystem::path CsmHandler::csmDir() const
	{
		return parentDir() / "CanopySurfaceModel";
	}
	std::filesystem::path CsmHandler::csmMetricDir() const
	{
		return parentDir() / "CanopyMetrics";
	}

	void CsmHandler::_initMetrics()
	{
		using oul = OutputUnitLabel;

		auto addMetric = [&](CsmMetricFunc fun, const std::string& name,
			oul unit, const std::string& desc) {
			_csmMetrics.emplace_back(name, fun, unit, desc);
			_csmMetrics.back().raster.create(getFullFilename(csmMetricDir(), name, unit), *_getter->metricAlign());
		};

		addMetric(&viewMax<metric_t, csm_t>, "MaxCSM", oul::Default,
			"The maximum value attained in the CSM.");
		addMetric(&viewMean<metric_t, csm_t>, "MeanCSM", oul::Default,
			"The mean of the values of the CSM.");
		addMetric(&viewStdDev<metric_t, csm_t>, "StdDevCSM", oul::Default,
			"The standard deviation of the values of the CSM.");
		addMetric(&viewRumple<metric_t, csm_t>, "RumpleCSM", oul::Unitless,
			"The surface area of the CSM, divided by the area of the ground beneath it. "
			"A larger value indicates a more complex canopy.");
	}

	CsmHandler::CSMMetricRaster::CSMMetricRaster(const std::string& name, CsmMetricFunc fun,
		OutputUnitLabel unit, const std::string& pdfDesc)
		: name(name), fun(fun), unit(unit), pdfDesc(pdfDesc)
	{
	}
}
