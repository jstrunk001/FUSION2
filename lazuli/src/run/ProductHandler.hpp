#pragma once
#ifndef LP_PRODUCT_HANDLER_H
#define LP_PRODUCT_HANDLER_H

#include"run_pch.hpp"
#include"..\parameters\ParameterGetter.hpp"

namespace lazuli {

	// Wraps a GDAL tiled GeoTIFF opened for write from the start of prepareForRun().
	// Eliminates the need to hold full-extent Raster<metric_t> in RAM for output products.
	// Thread-safe: a per-instance mutex serializes all RasterIO writes to the same file.
	class TiledMetricRaster {
	public:
		TiledMetricRaster() = default;
		~TiledMetricRaster() { close(); }

		// Non-copyable, movable
		TiledMetricRaster(const TiledMetricRaster&) = delete;
		TiledMetricRaster& operator=(const TiledMetricRaster&) = delete;
		TiledMetricRaster(TiledMetricRaster&& o) noexcept;
		TiledMetricRaster& operator=(TiledMetricRaster&& o) noexcept;

		// Creates the GeoTIFF on disk immediately with internal 512x512 tiling. The
		// intermediate file is written UNCOMPRESSED so per-LAS-file flushPending
		// re-writes update blocks in place (no compressed-tile append bloat). The
		// final on-disk file is rewritten with DEFLATE+PREDICTOR=3 by close(). Fills
		// all cells with nodata. Safe to call at prepareForRun() time.
		void create(const std::filesystem::path& path, const Alignment& align,
			float nodata = std::numeric_limits<float>::lowest());

		// Thread-safe single-cell write. cell is an index into the Alignment passed to create().
		void writeCell(cell_t cell, float value);

		// Thread-safe batch write. Writes a rectangular region in one RasterIO call.
		// xoff/yoff are pixel offsets into the global raster; data is row-major, xsize*ysize floats.
		// Use this instead of repeated writeCell calls for tile-sized regions (3E).
		void writeRegion(int xoff, int yoff, int xsize, int ysize, const float* data);

		// Accumulate a cell value for deferred batch write (3F).
		// Thread-safe; does not write to GDAL immediately. Call flushPending() to commit.
		void accumulateCell(cell_t cell, float value);

		// Flush all accumulated values to GDAL in sorted row/col order,
		// grouping contiguous column runs into single writeRegion calls (3F).
		void flushPending();

		// Flush and close the GDAL dataset. File is complete on disk after this call.
		// Safe to call multiple times.
		void close();

		bool isOpen() const { return _ds != nullptr; }

	private:
		GDALDataset*    _ds   = nullptr;
		GDALRasterBand* _band = nullptr;
		std::shared_ptr<Alignment> _align;
		std::unique_ptr<std::mutex> _writeMutex;
		std::unordered_map<cell_t, float> _pending; // deferred values for flushPending() (3F)
		std::filesystem::path _path; // remembered for compress-on-close (BF-04 real fix)
		float _nodata = std::numeric_limits<float>::lowest();
	};

	// A tiled GeoTIFF with several bands, written cell by cell like
	// TiledMetricRaster: all bands of a cell are queued together and written in
	// row order when flushPending() is called. Each band carries its name as
	// its GDAL description. The intermediate file is uncompressed and
	// pixel-interleaved; close() rewrites it with DEFLATE compression.
	class MultiBandMetricRaster {
	public:
		MultiBandMetricRaster() = default;
		~MultiBandMetricRaster() { close(); }

		MultiBandMetricRaster(const MultiBandMetricRaster&) = delete;
		MultiBandMetricRaster& operator=(const MultiBandMetricRaster&) = delete;

		// Creates the file with one band per name, every cell NoData
		void create(const std::filesystem::path& path, const Alignment& align,
			const std::vector<std::string>& bandNames,
			float nodata = std::numeric_limits<float>::lowest());

		// Queues the values of every band of one cell; values holds one value
		// per band, in band order. A NaN value is written as NoData.
		void accumulateCell(cell_t cell, const std::vector<float>& values);

		// Writes the queued cells
		void flushPending();

		// Writes band statistics, compresses the file, and closes it
		void close();

		bool isOpen() const { return _ds != nullptr; }
		size_t nBands() const { return _nBands; }
		const std::filesystem::path& path() const { return _path; }

	private:
		GDALDataset* _ds = nullptr;
		size_t _nBands = 0;
		std::shared_ptr<Alignment> _align;
		std::mutex _writeMutex;
		std::vector<cell_t> _pendingCells;
		std::vector<float> _pendingValues; // _nBands values per pending cell
		std::filesystem::path _path;
		float _nodata = std::numeric_limits<float>::lowest();
	};

	class PointMetricCalculator;
	class MetricFunc;
	class MetadataPdf;

	enum class OutputUnitLabel {
		Default, Radian, Percent, Unitless, Degree
	};

	// The extent of the metric cells a LAS file's points can fall in: the
	// file's extent, widened slightly on the right and bottom. Inside a grid, a
	// point on a cell edge belongs to the cell to its right and the cell below
	// it, so a point on the file's right or bottom edge falls in the cell just
	// past that edge when the edge is also a cell edge. The widening, far
	// smaller than a cell, adds that column and row; when the file edge is not
	// a cell edge it adds nothing. Handlers that count the files covering each
	// cell use it for the count, for finishing a file's cells, and for any
	// per-file grid, so all three agree (ISSUE-015).
	inline Extent metricCellExtent(const Extent& e, const Alignment& metricAlign) {
		coord_t xWiden = metricAlign.xres() * 0.001;
		coord_t yWiden = metricAlign.yres() * 0.001;
		return Extent(e.xmin(), e.xmax() + xWiden, e.ymin() - yWiden, e.ymax(), e.crs());
	}

	class ProductHandler {
	public:
		using ParamGetter = SharedParameterGetter;
		ProductHandler(ParamGetter* p);
		virtual ~ProductHandler() = default;

		virtual void prepareForRun() = 0;
		//this function can assume that all points pass all filters, are normalized to the ground
		//are in the same projection (including Z units) as the extent, and are contained in the extent
		virtual void handlePoints(const std::span<LasPoint>& points, const Extent& e, size_t index) = 0;
		virtual void finishLasFile(const Extent& e, size_t index) = 0;
		//called instead of finishLasFile for a file that gives no usable points or cannot be read.
		//Handlers that count the files still to come for each cell must lower their counts here;
		//otherwise cells the file has in common with other files are never finished.
		//e is the file's entry in lasExtents(), the same extent the counts were made from
		virtual void skipLasFile(const Extent& e, size_t index) {}
		virtual void handleDem(const Raster<coord_t>& dem, size_t index) = 0;
		virtual void handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile) = 0;
		virtual void cleanup() = 0;
		virtual void reset() = 0;
		virtual bool doThisProduct() = 0;
		virtual std::string name() = 0;

		virtual void describeInPdf(MetadataPdf& pdf) = 0;

		std::filesystem::path parentDir() const;
		std::filesystem::path tempDir() const;

		//generates an appropriate filename for a "normal" metric
		std::filesystem::path getFullFilename(const std::filesystem::path& dir, const std::string& baseName,
			OutputUnitLabel u, const std::string& extension = "tif") const;
		//generates an appropriate filename for a temporary file which needs to be indexed for later recovery
		std::filesystem::path getFullTempFilename(const std::filesystem::path& dir, const std::string& baseName,
			OutputUnitLabel u, size_t index, const std::string& extension = "tif") const;
		//generates an appropriate filename for a file which needs to be indexed by the tile it represents
		std::filesystem::path getFullTileFilename(const std::filesystem::path& dir, const std::string& baseName,
			OutputUnitLabel u, cell_t tile, const std::string& extension = "tif") const;

	protected:
		ParamGetter* _sharedGetter;
		void deleteTempDirIfEmpty() const;

		template<class T>
		void writeRasterLogErrors(const std::filesystem::path& filename, Raster<T>& r) const;

		template<class GEOMETRY>
		void writeVectorLogErrors(const std::filesystem::path& filename, VectorDataset<GEOMETRY>& v) const;

		template<class T>
		Raster<T> getEmptyRasterFromTile(cell_t tile, const Alignment& a, coord_t minBufferMeters) const;

		// The cells of a that cover the whole tile and a buffer around it
		Alignment tileAlign(cell_t tile, const Alignment& a, coord_t minBufferMeters) const;

		// The part of a tile that this run writes: all of it, or what lies inside the block
		Extent tileExtent(cell_t tile) const;

		void tryRemove(std::filesystem::path p);

		template<class T>
		std::optional<Raster<T>> tryOpenRaster(const std::filesystem::path& filename, bool warnOnFailure = true) const
		{
			try {
				Raster<T> r(filename.string());
				// BF-03: Lazuli temp rasters are always written in the canonical output CRS
				// (metricAlign), but GeoTIFF/WKT round-tripping produces a slightly different
				// WKT on read-back. Strict CRS checks in Extent::overlaps and cropRaster then
				// throw CRSMismatchException. Force the canonical CRS here so all consumers
				// see one CRS object. Same workaround as 2A in CsmHandler.
				r.defineCRS(_sharedGetter->metricAlign()->crs());
				return r;
			}
			catch (...) {
				if (warnOnFailure) {
					LazuliLogger::getLogger().logWarning("Error opening raster file: " + filename.string());
				}
                return std::nullopt;
			}
        }
		template<class T>
		std::optional<Raster<T>> tryOpenRaster(const std::filesystem::path& filename, const Extent& e, SnapType snap, bool warnOnFailure = true) const {
			try {
				Raster<T> r(filename.string(), e, snap);
				// BF-03: see overload above.
				r.defineCRS(_sharedGetter->metricAlign()->crs());
				return r;
			}
			catch (...) {
				if (warnOnFailure) {
					LazuliLogger::getLogger().logWarning("Unable to open raster file: " + filename.string());
				}
				return std::nullopt;
            }
		}
	};

	class HandlerRegistrar {
	public:
		static HandlerRegistrar& get();
        size_t registerHandlerFactory(std::function<ProductHandler*(void)> factory);
		void initHandlers();
        std::vector<ProductHandler*>::iterator begin();
        std::vector<ProductHandler*>::iterator end();
        std::vector<ProductHandler*>::const_iterator begin() const;
        std::vector<ProductHandler*>::const_iterator end() const;

        template<class HANDLER>
        HANDLER* getHandler();
        template<class HANDLER>
        const HANDLER* getHandler() const;

        size_t size() const;

		template<class HANDLER>
		size_t replaceHandlerWithMod(ProductHandler* newBehavior);
	private:
        HandlerRegistrar() = default;
        std::vector<std::function<ProductHandler*(void)>> _factories;
        std::vector<ProductHandler*> _handlers;
	};

#define HANDLER_REGISTER_DECLARATION \
	static size_t handlerRegisteredIndex;
#define HANDLER_REGISTER_DEFINITION(CLASSNAME) \
	size_t CLASSNAME::handlerRegisteredIndex = HandlerRegistrar::get().registerHandlerFactory([]() { \
		return new CLASSNAME(&parameterManager()); \
	});

	template<class T>
	inline void ProductHandler::writeRasterLogErrors(const std::filesystem::path& filename, Raster<T>& r) const
	{
		namespace fs = std::filesystem;
		LazuliLogger& log = LazuliLogger::getLogger();

		// error_code form — tolerate directories that already exist or are in a
		// "pending delete" state from a prior run's locked files (Windows quirk).
		std::error_code ec;
		fs::create_directories(filename.parent_path(), ec);

		try {
			r.writeRaster(filename.string());
		}
		catch (const InvalidRasterFileException&) {
			LazuliLogger::getLogger().countOutputFailure("Error writing " + filename.string());
		}
	}
	template<class GEOMETRY>
	inline void ProductHandler::writeVectorLogErrors(const std::filesystem::path& filename, VectorDataset<GEOMETRY>& v) const
	{
		namespace fs = std::filesystem;
		LazuliLogger& log = LazuliLogger::getLogger();

		std::error_code ec;
		fs::create_directories(filename.parent_path(), ec);

		try {
			v.writeShapefile(filename.string());
		}
		catch (const InvalidVectorFileException&) {
			LazuliLogger::getLogger().countOutputFailure("Error writing " + filename.string());
		}
	}
	template<class T>
	inline Raster<T> ProductHandler::getEmptyRasterFromTile(cell_t tile, const Alignment& a, coord_t minBufferMeters) const
	{
		return Raster<T>(tileAlign(tile, a, minBufferMeters));
	}
	inline Alignment ProductHandler::tileAlign(cell_t tile, const Alignment& a, coord_t minBufferMeters) const
	{
		std::shared_ptr<Alignment> layout = _sharedGetter->layout();
		std::shared_ptr<Alignment> metricAlign = _sharedGetter->metricAlign();
		Extent thistile = layout->extentFromCell(tile);

		//The buffering ensures CSM metrics don't suffer from edge effects
		coord_t bufferDist = linearUnitPresets::meter.convertOneFromThis(minBufferMeters, layout->crs().getXYLinearUnits());
		if (bufferDist > 0) {
			bufferDist = std::max(std::max(metricAlign->xres(), metricAlign->yres()), bufferDist);
		}
		Extent bufferExt = Extent(thistile.xmin() - bufferDist, thistile.xmax() + bufferDist, thistile.ymin() - bufferDist, thistile.ymax() + bufferDist);
		return cropAlignment(a, bufferExt, SnapType::ll);
	}
	inline Extent ProductHandler::tileExtent(cell_t tile) const
	{
		Extent whole = _sharedGetter->layout()->extentFromCell(tile);
		const GridWindow& window = _sharedGetter->metricWindow();
		return window.isWhole ? whole : cropExtent(whole, window.extent);
	}

    template<class HANDLER>
	inline HANDLER* HandlerRegistrar::getHandler()
	{
        return dynamic_cast<HANDLER*>(_handlers[HANDLER::handlerRegisteredIndex]);
    }
    template<class HANDLER>
	inline const HANDLER* HandlerRegistrar::getHandler() const
	{
		return dynamic_cast<const HANDLER*>(_handlers[HANDLER::handlerRegisteredIndex]);
	}

    template<class HANDLER>
	inline size_t HandlerRegistrar::replaceHandlerWithMod(ProductHandler* newBehavior)
	{
		HANDLER* oldBehavior = getHandler<HANDLER>();
        _handlers[HANDLER::handlerRegisteredIndex] = newBehavior;
        delete oldBehavior;
	}
}

#endif