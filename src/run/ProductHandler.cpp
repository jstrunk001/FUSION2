#include"run_pch.hpp"
#include"ProductHandler.hpp"
#include"PointMetricCalculator.hpp"
#include<cpl_error.h>
#include<numeric>

namespace lazuli {

	// ─── TiledMetricRaster ────────────────────────────────────────────────────

	TiledMetricRaster::TiledMetricRaster(TiledMetricRaster&& o) noexcept
		: _ds(o._ds), _band(o._band), _align(std::move(o._align)),
		  _writeMutex(std::move(o._writeMutex)),
		  _path(std::move(o._path)), _nodata(o._nodata)
	{
		o._ds = nullptr;
		o._band = nullptr;
	}

	TiledMetricRaster& TiledMetricRaster::operator=(TiledMetricRaster&& o) noexcept
	{
		if (this != &o) {
			close();
			_ds = o._ds;
			_band = o._band;
			_align = std::move(o._align);
			_writeMutex = std::move(o._writeMutex);
			_path = std::move(o._path);
			_nodata = o._nodata;
			o._ds = nullptr;
			o._band = nullptr;
		}
		return *this;
	}

	void TiledMetricRaster::create(const std::filesystem::path& path,
		const Alignment& align, float nodata)
	{
		// Use error_code form so a prior-run directory that tryRemove couldn't
		// fully clean (e.g. because QGIS still has a VRT open on Windows) doesn't
		// throw here. If the directory already exists we just proceed to write
		// into it; if it genuinely cannot be created, the GDAL Create() call below
		// will surface the real problem with a targeted warning.
		std::error_code ec;
		std::filesystem::create_directories(path.parent_path(), ec);

		GDALDriver* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
		if (!driver) {
			LazuliLogger::getLogger().logWarning("GTiff GDAL driver not available");
			return;
		}

		// BF-04 (real fix): write the intermediate UNCOMPRESSED. The
		// initial BIGTIFF=YES+PREDICTOR=3 fix (commit e5fbe7e) lifted the 4 GB
		// classic-TIFF cap, but at full-Idaho scale the per-LAS-file flushPending
		// loop still triggered DEFLATE block-rewrite append bloat — files grew to
		// ~8 GB each (28 rasters × 8 GB filled the disk and truncated the run).
		// Uncompressed Float32 blocks are overwritten in place, so no bloat. The
		// final on-disk file is rewritten with DEFLATE+PREDICTOR=3 by close().
		// BIGTIFF=IF_SAFER auto-promotes if the uncompressed canvas exceeds 4 GB.
		const char* opts[] = {
			"TILED=YES", "BLOCKXSIZE=512", "BLOCKYSIZE=512",
			"BIGTIFF=IF_SAFER",
			nullptr
		};
		_ds = driver->Create(path.string().c_str(),
			(int)align.ncol(), (int)align.nrow(), 1, GDT_Float32,
			const_cast<char**>(opts));
		if (!_ds) {
			LazuliLogger::getLogger().countOutputFailure("Failed to create tiled raster: " + path.string());
			return;
		}

		// Geotransform: [xmin, xres, 0, ymax, 0, -yres]
		double gt[6] = { align.xmin(), align.xres(), 0.0,
						 align.ymax(), 0.0,           -align.yres() };
		_ds->SetGeoTransform(gt);

		std::string wkt = align.crs().getCompleteWKT();
		if (!wkt.empty()) {
			_ds->SetProjection(wkt.c_str());
		}

		_band = _ds->GetRasterBand(1);
		_band->SetNoDataValue((double)nodata);
		CPLPushErrorHandler(CPLQuietErrorHandler);
		_band->Fill((double)nodata);
		CPLPopErrorHandler();

		_align = std::make_shared<Alignment>(align);
		_writeMutex = std::make_unique<std::mutex>();
		_path = path;
		_nodata = nodata;
	}

	void TiledMetricRaster::writeCell(cell_t cell, float value)
	{
		if (!_band) { return; }
		int col = (int)_align->colFromCell(cell);
		int row = (int)_align->rowFromCell(cell);
		std::lock_guard<std::mutex> lock(*_writeMutex);
		_band->RasterIO(GF_Write, col, row, 1, 1, &value, 1, 1, GDT_Float32, 0, 0);
	}

	void TiledMetricRaster::accumulateCell(cell_t cell, float value)
	{
		if (!_band) { return; }
		std::lock_guard<std::mutex> lock(*_writeMutex);
		_pending[cell] = value;
	}

	void TiledMetricRaster::flushPending()
	{
		if (!_band) { return; }
		std::lock_guard<std::mutex> lock(*_writeMutex);
		if (_pending.empty()) { return; }

		// Sort by row, then col — enables contiguous column-run batching
		std::vector<std::pair<cell_t, float>> sorted(_pending.begin(), _pending.end());
		_pending.clear();
		std::sort(sorted.begin(), sorted.end(), [&](const auto& a, const auto& b) {
			rowcol_t rowA = (rowcol_t)_align->rowFromCellUnsafe(a.first);
			rowcol_t rowB = (rowcol_t)_align->rowFromCellUnsafe(b.first);
			if (rowA != rowB) return rowA < rowB;
			return _align->colFromCellUnsafe(a.first) < _align->colFromCellUnsafe(b.first);
		});

		// Write contiguous column runs as single RasterIO calls
		size_t i = 0;
		while (i < sorted.size()) {
			int row = (int)_align->rowFromCellUnsafe(sorted[i].first);
			int col = (int)_align->colFromCellUnsafe(sorted[i].first);
			std::vector<float> run;
			run.push_back(sorted[i].second);
			size_t j = i + 1;
			while (j < sorted.size()) {
				int nextRow = (int)_align->rowFromCellUnsafe(sorted[j].first);
				int nextCol = (int)_align->colFromCellUnsafe(sorted[j].first);
				if (nextRow == row && nextCol == col + (int)run.size()) {
					run.push_back(sorted[j].second);
					++j;
				} else {
					break;
				}
			}
			CPLErr err = _band->RasterIO(GF_Write, col, row, (int)run.size(), 1,
				run.data(), (int)run.size(), 1, GDT_Float32, 0, 0);
			if (err != CE_None) {
				LazuliLogger::getLogger().countOutputFailure("Write failed for " + _path.string());
			}
			i = j;
		}
	}

	void TiledMetricRaster::writeRegion(int xoff, int yoff, int xsize, int ysize, const float* data)
	{
		if (!_band || xsize <= 0 || ysize <= 0) { return; }
		std::lock_guard<std::mutex> lock(*_writeMutex);
		CPLErr err = _band->RasterIO(GF_Write, xoff, yoff, xsize, ysize,
			const_cast<float*>(data), xsize, ysize, GDT_Float32, 0, 0);
		if (err != CE_None) {
			LazuliLogger::getLogger().countOutputFailure("Write failed for " + _path.string());
		}
	}

	void TiledMetricRaster::close()
	{
		if (!_ds) { return; }

		// BF-04 real fix: rewrite the uncompressed intermediate as DEFLATE+PREDICTOR=3.
		// We CreateCopy from the still-open uncompressed dataset to a sibling temp file,
		// then close both and atomically replace the original.  If anything in the
		// compression path fails we leave the uncompressed file in place rather than
		// destroying the data — the user can recover with gdal_translate.
		namespace fs = std::filesystem;
		fs::path srcPath = _path;
		fs::path tmpPath = srcPath;
		tmpPath += ".compressing.tif";

		// BF-01: compute statistics on the source band before CreateCopy so the
		// final TIF carries STATISTICS_MINIMUM/MAXIMUM/MEAN/STDDEV metadata. GIS
		// tools (QGIS, ArcGIS) use these for the default symbology stretch
		// instead of falling back to the data min/max — which, on rasters with
		// any NoData-sentinel-shaped values not filtered by the renderer, would
		// span the full ±FLT_MAX range and render the layer effectively blank.
		// bApproxOK=TRUE — GDAL is allowed to subsample (typically every Nth
		// pixel or a representative subset of tile blocks). On a 22M-cell
		// Idaho-scale Float32 raster the exact scan took ~8 s/raster; with
		// ~50+ output rasters per run that adds up. Subsampled stats are
		// accurate enough for symbology stretch, and the call returns in
		// fractions of a second. Errors (e.g. all-NoData raster) are
		// tolerated — we just skip stats.
		if (_band) {
			double bMin, bMax, bMean, bStd;
			CPLPushErrorHandler(CPLQuietErrorHandler);
			_band->ComputeStatistics(TRUE, &bMin, &bMax, &bMean, &bStd,
				nullptr, nullptr);
			CPLPopErrorHandler();
		}

		if (GDALFlushCache(_ds) != CE_None) {
			LazuliLogger::getLogger().countOutputFailure("Write failed for " + _path.string());
		}

		GDALDriver* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
		GDALDataset* compressed = nullptr;
		if (driver && !srcPath.empty()) {
			const char* copyOpts[] = {
				"TILED=YES", "BLOCKXSIZE=512", "BLOCKYSIZE=512",
				"COMPRESS=DEFLATE", "PREDICTOR=3", "BIGTIFF=IF_SAFER",
				nullptr
			};
			CPLPushErrorHandler(CPLQuietErrorHandler);
			compressed = driver->CreateCopy(tmpPath.string().c_str(), _ds,
				FALSE, const_cast<char**>(copyOpts), nullptr, nullptr);
			CPLPopErrorHandler();
		}

		// Release the source file handle before any rename/remove.
		GDALClose(_ds);
		_ds = nullptr;
		_band = nullptr;

		if (!compressed) {
			if (!srcPath.empty()) {
				LazuliLogger::getLogger().countOutputFailure(
					"Compressed-final rewrite failed for " + srcPath.string()
					+ "; uncompressed intermediate left in place "
					+ "(run gdal_translate -co COMPRESS=DEFLATE -co PREDICTOR=3 manually to reclaim space)");
			}
			return;
		}

		GDALClose(compressed);

		std::error_code ec;
		fs::remove(srcPath, ec);
		if (ec) {
			LazuliLogger::getLogger().logWarning(
				"Could not remove uncompressed intermediate " + srcPath.string()
				+ " (" + ec.message() + "); compressed copy left at "
				+ tmpPath.string());
			return;
		}
		fs::rename(tmpPath, srcPath, ec);
		if (ec) {
			LazuliLogger::getLogger().countOutputFailure(
				"Could not rename compressed " + tmpPath.string()
				+ " back to " + srcPath.string() + " (" + ec.message() + ")");
		}
	}

	// ─── MultiBandMetricRaster ────────────────────────────────────────────────

	void MultiBandMetricRaster::create(const std::filesystem::path& path, const Alignment& align,
		const std::vector<std::string>& bandNames, float nodata)
	{
		// 1. make the folder, then the uncompressed, tiled, pixel-interleaved file
		std::error_code ec;
		std::filesystem::create_directories(path.parent_path(), ec);

		GDALDriver* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
		if (!driver || bandNames.empty()) {
			LazuliLogger::getLogger().countOutputFailure("Cannot create multiband raster: " + path.string());
			return;
		}
		const char* opts[] = {
			"TILED=YES", "BLOCKXSIZE=512", "BLOCKYSIZE=512",
			"INTERLEAVE=PIXEL", "BIGTIFF=IF_SAFER",
			nullptr
		};
		_ds = driver->Create(path.string().c_str(),
			(int)align.ncol(), (int)align.nrow(), (int)bandNames.size(), GDT_Float32,
			const_cast<char**>(opts));
		if (!_ds) {
			LazuliLogger::getLogger().countOutputFailure("Failed to create multiband raster: " + path.string());
			return;
		}

		// 2. georeferencing
		double gt[6] = { align.xmin(), align.xres(), 0.0,
						 align.ymax(), 0.0,           -align.yres() };
		_ds->SetGeoTransform(gt);
		std::string wkt = align.crs().getCompleteWKT();
		if (!wkt.empty()) {
			_ds->SetProjection(wkt.c_str());
		}

		// 3. band names and NoData; every cell starts as NoData
		for (size_t b = 0; b < bandNames.size(); ++b) {
			GDALRasterBand* band = _ds->GetRasterBand((int)b + 1);
			band->SetDescription(bandNames[b].c_str());
			band->SetNoDataValue((double)nodata);
			CPLPushErrorHandler(CPLQuietErrorHandler);
			band->Fill((double)nodata);
			CPLPopErrorHandler();
		}

		_nBands = bandNames.size();
		_align = std::make_shared<Alignment>(align);
		_path = path;
		_nodata = nodata;
	}

	void MultiBandMetricRaster::accumulateCell(cell_t cell, const std::vector<float>& values)
	{
		if (!_ds) {
			return;
		}
		std::lock_guard<std::mutex> lock(_writeMutex);
		_pendingCells.push_back(cell);
		for (size_t b = 0; b < _nBands; ++b) {
			float value = (b < values.size()) ? values[b] : _nodata;
			_pendingValues.push_back(std::isnan(value) ? _nodata : value);
		}
	}

	void MultiBandMetricRaster::flushPending()
	{
		if (!_ds) {
			return;
		}
		std::lock_guard<std::mutex> lock(_writeMutex);
		if (_pendingCells.empty()) {
			return;
		}

		// 1. order the queued cells by row, then column
		std::vector<size_t> order(_pendingCells.size());
		std::iota(order.begin(), order.end(), 0);
		std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
			return _pendingCells[a] < _pendingCells[b];
			});

		// 2. write each run of adjacent cells in one row as one call, with the
		//    run's values arranged band by band
		std::vector<float> runBuffer;
		size_t i = 0;
		while (i < order.size()) {

			// A. find the end of this run
			cell_t firstCell = _pendingCells[order[i]];
			int row = (int)_align->rowFromCellUnsafe(firstCell);
			int col = (int)_align->colFromCellUnsafe(firstCell);
			size_t runLength = 1;
			while (i + runLength < order.size()) {
				cell_t nextCell = _pendingCells[order[i + runLength]];
				bool isSameRow = (int)_align->rowFromCellUnsafe(nextCell) == row;
				bool isNextCol = (int)_align->colFromCellUnsafe(nextCell) == col + (int)runLength;
				if (!(isSameRow && isNextCol)) {
					break;
				}
				runLength++;
			}

			// B. arrange the run's values band by band
			runBuffer.resize(runLength * _nBands);
			for (size_t k = 0; k < runLength; ++k) {
				const float* cellValues = &_pendingValues[order[i + k] * _nBands];
				for (size_t b = 0; b < _nBands; ++b) {
					runBuffer[b * runLength + k] = cellValues[b];
				}
			}

			// C. write all bands of the run
			CPLErr err = _ds->RasterIO(GF_Write, col, row, (int)runLength, 1,
				runBuffer.data(), (int)runLength, 1, GDT_Float32,
				(int)_nBands, nullptr, 0, 0, 0);
			if (err != CE_None) {
				LazuliLogger::getLogger().countOutputFailure("Write failed for " + _path.string());
			}
			i += runLength;
		}

		_pendingCells.clear();
		_pendingValues.clear();
	}

	void MultiBandMetricRaster::close()
	{
		if (!_ds) {
			return;
		}
		namespace fs = std::filesystem;
		flushPending();

		// 1. approximate band statistics, so GIS software can choose a display stretch
		for (size_t b = 0; b < _nBands; ++b) {
			double bMin, bMax, bMean, bStd;
			CPLPushErrorHandler(CPLQuietErrorHandler);
			_ds->GetRasterBand((int)b + 1)->ComputeStatistics(TRUE, &bMin, &bMax, &bMean, &bStd, nullptr, nullptr);
			CPLPopErrorHandler();
		}
		if (GDALFlushCache(_ds) != CE_None) {
			LazuliLogger::getLogger().countOutputFailure("Write failed for " + _path.string());
		}

		// 2. write a compressed copy next to the file
		fs::path tmpPath = _path;
		tmpPath += ".compressing.tif";
		GDALDriver* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
		GDALDataset* compressed = nullptr;
		if (driver) {
			const char* copyOpts[] = {
				"TILED=YES", "BLOCKXSIZE=512", "BLOCKYSIZE=512",
				"INTERLEAVE=PIXEL", "COMPRESS=DEFLATE", "PREDICTOR=3", "BIGTIFF=IF_SAFER",
				nullptr
			};
			CPLPushErrorHandler(CPLQuietErrorHandler);
			compressed = driver->CreateCopy(tmpPath.string().c_str(), _ds,
				FALSE, const_cast<char**>(copyOpts), nullptr, nullptr);
			CPLPopErrorHandler();
		}
		GDALClose(_ds);
		_ds = nullptr;

		if (!compressed) {
			LazuliLogger::getLogger().countOutputFailure("Compressed rewrite failed for " + _path.string()
				+ "; the uncompressed file was left in place");
			return;
		}
		GDALClose(compressed);

		// 3. replace the uncompressed file with the compressed copy
		std::error_code ec;
		fs::remove(_path, ec);
		if (ec) {
			LazuliLogger::getLogger().logWarning("Could not remove uncompressed " + _path.string()
				+ " (" + ec.message() + "); compressed copy left at " + tmpPath.string());
			return;
		}
		fs::rename(tmpPath, _path, ec);
		if (ec) {
			LazuliLogger::getLogger().countOutputFailure("Could not rename " + tmpPath.string()
				+ " to " + _path.string() + " (" + ec.message() + ")");
		}
	}

	// ─── ProductHandler ───────────────────────────────────────────────────────

	ProductHandler::ProductHandler(ParamGetter* p) : _sharedGetter(p)
	{
		if (p == nullptr) {
			throw std::invalid_argument("ParamGetter is null");
		}
	}
	std::filesystem::path ProductHandler::parentDir() const
	{
		return _sharedGetter->outFolder();
	}
	std::filesystem::path ProductHandler::tempDir() const
	{
		return parentDir() / "Temp";
	}

	void ProductHandler::deleteTempDirIfEmpty() const
	{
		namespace fs = std::filesystem;
		if (fs::exists(tempDir()) && fs::is_empty(tempDir())) {
			fs::remove(tempDir());
		}
	}
	void ProductHandler::tryRemove(std::filesystem::path p)
	{
		try {
			std::filesystem::remove_all(p);
		}
		catch (...) {
			LazuliLogger::getLogger().logWarning("Unable to delete " + p.string());
		}
	}
	std::filesystem::path ProductHandler::getFullFilename(const std::filesystem::path& dir,
		const std::string& baseName, OutputUnitLabel u, const std::string& extension) const
	{
		std::string unitString;
		using oul = OutputUnitLabel;
		if (u == oul::Default) {
			// Cat 22 followup: every Default caller in the codebase labels a
			// vertical quantity (Height_*, MeanElevation, taoHeight, etc.), so
			// the suffix must come from the vertical output unit, not the
			// horizontal outUnits().  For SAME / CUSTOM vert-unit modes
			// vertUnits() === outUnits() so this is a no-op for existing users.
			LinearUnit outUnit = _sharedGetter->vertUnits();
			std::regex meterregex{ ".*met.*",std::regex::icase };
			std::regex footregex{ ".*f(o|e)(o|e)t.*",std::regex::icase };
			if (std::regex_match(outUnit.name(), meterregex)) {
				unitString = "_Meters";
			}
			else if (std::regex_match(outUnit.name(), footregex)) {
				unitString = "_Feet";
			}
		}
		else if (u == oul::Percent) {
			unitString = "_Percent";
		}
		else if (u == oul::Radian) {
			unitString = "_Radians";
		}
		else if (u == oul::Degree) {
			unitString = "_Degrees";
		}
		std::string runName = (_sharedGetter->name().size() && _sharedGetter->prependName()) ? _sharedGetter->name() + "_" : "";
		std::filesystem::path fullPath = dir / (runName + baseName + unitString + "." + extension);
		return fullPath;
	}
	std::filesystem::path ProductHandler::getFullTempFilename(const std::filesystem::path& dir,
		const std::string& baseName, OutputUnitLabel u, size_t index, const std::string& extension) const
	{
		return getFullFilename(dir, baseName + "_" + std::to_string(index), u, extension);
	}
	std::filesystem::path ProductHandler::getFullTileFilename(const std::filesystem::path& dir,
		const std::string& baseName, OutputUnitLabel u, cell_t tile, const std::string& extension) const
	{

		return getFullFilename(dir, baseName + "_" + _sharedGetter->layoutTileName(tile), u, extension);
	}

	HandlerRegistrar& HandlerRegistrar::get()
	{
		static HandlerRegistrar instance;
		return instance;
    }
	size_t HandlerRegistrar::registerHandlerFactory(std::function<ProductHandler*(void)> factory)
	{
		_factories.push_back(factory);
        return _factories.size() - 1;
	}
	size_t HandlerRegistrar::size() const
	{
		return _handlers.size();
	}
	void HandlerRegistrar::initHandlers()
	{
		_handlers.clear();
		for (auto& factory : _factories) {
			_handlers.push_back(factory());
        }
	}
	std::vector<ProductHandler*>::iterator HandlerRegistrar::begin()
	{
		return _handlers.begin();
    }
	std::vector<ProductHandler*>::iterator HandlerRegistrar::end()
	{
		return _handlers.end();
	}
	std::vector<ProductHandler*>::const_iterator HandlerRegistrar::begin() const
	{
		return _handlers.cbegin();
    }
	std::vector<ProductHandler*>::const_iterator HandlerRegistrar::end() const
	{
		return _handlers.cend();
	}



}