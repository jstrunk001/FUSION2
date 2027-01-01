#include"run_pch.hpp"
#include"FineIntHandler.hpp"
#include"..\parameters\LazuliParameters.hpp"
#include"LazuliController.hpp"
#include"..\utils\VrtWriter.hpp"
#include"..\utils\DiagnosticGeopackage.hpp"

namespace lazuli {
	HANDLER_REGISTER_DEFINITION(FineIntHandler);
	void FineIntHandler::reset()
	{
		*this = FineIntHandler(_getter);
	}

	bool FineIntHandler::doThisProduct()
	{
		return _getter->doFineInt();
	}

	std::string FineIntHandler::name()
	{
		return "Fine Int";
	}

	FineIntHandler::FineIntHandler(ParamGetter* p) : ProductHandler(p)
	{
		_getter = p;
	}
	void FineIntHandler::prepareForRun()
	{
		tryRemove(fineIntDir());
		tryRemove(fineIntTempDir());

		_fineIntBaseName = _getter->fineIntCanopyCutoff() > std::numeric_limits<coord_t>::lowest() ? "MeanCanopyIntensity" : "MeanIntensity";
	}
	void FineIntHandler::handlePoints(const std::span<LasPoint>& points, const Extent& e, size_t index)
	{
		LazuliLogger& log = LazuliLogger::getLogger();

		log.beginVerboseBenchmarkTimer("Assigning points to intensity cells");
		NumDenom* sums = nullptr;
		{
			std::scoped_lock lock{ *_tilesMutex };
			auto it = _tiles.find(index);
			if (it == _tiles.end()) {
				Alignment thisAlign = cropAlignment(*_getter->fineIntAlign(), e, SnapType::out);
				it = _tiles.emplace(index, NumDenom(thisAlign)).first;
			}
			sums = &it->second;
		}

		Raster<intensity_t>& numerator = sums->num;
		Raster<intensity_t>& denominator = sums->denom;

		coord_t cutoff = _getter->fineIntCanopyCutoff();
		for (const LasPoint& p : points) {
			if (p.z < cutoff) {
				continue;
			}
			cell_t cell = numerator.cellFromXYUnsafe(p.x, p.y);
			numerator[cell].value() += p.intensity;
			denominator[cell].value()++;
		}
		log.pauseVerboseBenchmarkTimer("Assigning points to intensity cells");
	}
	void FineIntHandler::finishLasFile(const Extent& e, size_t index)
	{
		NumDenom* sums = nullptr;
		{
			std::scoped_lock lock{ *_tilesMutex };
			auto it = _tiles.find(index);
			if (it == _tiles.end()) {
				return; // none of the file's points reached this handler
			}
			sums = &it->second;
		}
		Raster<intensity_t>& numerator = sums->num;
		Raster<intensity_t>& denominator = sums->denom;

		LazuliLogger::getLogger().endVerboseBenchmarkTimer("Assigning points to intensity cells");

		//there are many more points than cells, so rearranging work to be O(cells) instead of O(points) is generally worth it, even if it's a bit awkward
		for (cell_t cell : CellIterator(denominator)) {
			if (denominator[cell].value() > 0) {
				denominator[cell].has_value() = true;
				numerator[cell].has_value() = true;
			}
		}

		writeRasterLogErrors(getFullTempFilename(fineIntTempDir(), _numeratorBasename, OutputUnitLabel::Unitless, index), numerator);
		writeRasterLogErrors(getFullTempFilename(fineIntTempDir(), _denominatorBasename, OutputUnitLabel::Unitless, index), denominator);

		std::scoped_lock lock{ *_tilesMutex };
		_tiles.erase(index);
	}
	void FineIntHandler::skipLasFile(const Extent& e, size_t index)
	{
		// drop anything read before the file failed
		std::scoped_lock lock{ *_tilesMutex };
		_tiles.erase(index);
	}
	void FineIntHandler::handleDem(const Raster<coord_t>& dem, size_t index)
	{
	}
	void FineIntHandler::handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile)
	{

		LazuliLogger& log = LazuliLogger::getLogger();

		log.beginVerboseBenchmarkTimer("Mosaic temporary intensity files");
		Alignment tileCells = tileAlign(tile, *_getter->fineIntAlign(), 0.);
		if (!_getter->metricWindow().isWhole) {
			// Snapped on the grid of the whole project, so that the rasters of neighboring blocks
			// neither overlap nor leave a gap
			const Extent inBlock = _getter->fineIntAlign()->alignExtent(tileExtent(tile), SnapType::near);
			if (!tileCells.overlaps(inBlock)) {
				log.endVerboseBenchmarkTimer("Mosaic temporary intensity files");
				return;
			}
			tileCells = cropAlignment(tileCells, inBlock, SnapType::near);
		}
		Raster<intensity_t> numerator{ tileCells };
		Raster<intensity_t> denominator{ (Alignment)numerator };

		Extent extentWithData;
		bool extentInit = false;

		const std::vector<Extent>& lasExtents = _getter->lasExtents();
		for (size_t i = 0; i < lasExtents.size(); ++i) {
			Extent thisext = lasExtents[i]; //intentional copy

			//Because the geotiff format doesn't store the entire WKT, you will sometimes end up in the situation where the WKT you set
			//and the WKT you get by writing and then reading a tif are not the same
			//This is mostly harmless but it does cause proj's is_equivalent functions to return false sometimes
			//In this case, we happen to know that the files we're going to be reading are the same CRS as thisext, regardless of slight WKT differences,
			//so we give it an empty CRS to force all isConsistent functions to return true
			thisext.defineCRS(CoordRef());

			if (!thisext.overlaps(numerator)) {
				continue;
			}
			thisext = cropExtent(thisext, numerator);

			//in certain circumstances, writing a raster to the harddrive and then reading it back off will cause very minor differences to the CRS which cause them to not register as consistent.
			//this slightly hacky solution sidesteps that problem
			Extent e = (Extent)numerator;
			e.defineCRS(CoordRef(""));

			std::optional<Raster<intensity_t>> thisNumeratorOpt = tryOpenRaster<intensity_t>(
				getFullTempFilename(fineIntTempDir(), _numeratorBasename, OutputUnitLabel::Unitless, i));
			if (!thisNumeratorOpt) {
				continue;
			}
            std::optional<Raster<intensity_t>> thisDenominatorOpt = tryOpenRaster<intensity_t>(
                getFullTempFilename(fineIntTempDir(), _denominatorBasename, OutputUnitLabel::Unitless, i));
			if (!thisDenominatorOpt) {
				continue;
			}
			thisNumeratorOpt->defineCRS(numerator.crs());
			thisDenominatorOpt->defineCRS(denominator.crs());
			if (!thisNumeratorOpt->overlaps(numerator) || !thisDenominatorOpt->overlaps(denominator)) {
				continue;
			}
			Raster<intensity_t> croppedNum = cropRaster(*thisNumeratorOpt, numerator, SnapType::near);
			Raster<intensity_t> croppedDen = cropRaster(*thisDenominatorOpt, denominator, SnapType::near);
			croppedNum.defineCRS(numerator.crs());
			croppedDen.defineCRS(denominator.crs());

			numerator.overlay(croppedNum, [](intensity_t a, intensity_t b) {return a + b; });
			denominator.overlay(croppedDen, [](intensity_t a, intensity_t b) {return a + b; });

			if (!extentInit) {
				extentInit = true;
				extentWithData = numerator;
			}
			else {
				extentWithData = extendExtent(extentWithData, numerator);
			}
		}

		if (!denominator.hasAnyValue()) {
			log.endVerboseBenchmarkTimer("Mosaic temporary intensity files");
			return;
		}

		Raster<intensity_t> meanIntensity = numerator / denominator;
		meanIntensity = cropRaster(meanIntensity, extentWithData, SnapType::out);
		auto intTilePath = getFullTileFilename(fineIntDir(), _fineIntBaseName, OutputUnitLabel::Unitless, tile);
		writeRasterLogErrors(intTilePath, meanIntensity);
		DiagnosticGeopackage::get().addIntensityTile(
			static_cast<size_t>(tile), intTilePath,
			meanIntensity.xres(), meanIntensity.yres());
		log.endVerboseBenchmarkTimer("Mosaic temporary intensity files");
	}
	void FineIntHandler::cleanup() {
		tryRemove(fineIntTempDir());
		deleteTempDirIfEmpty();

		// 7B (intensity): mosaic VRT across all intensity tiles
		VrtWriter::writeMosaicVrt(
			getFullFilename(fineIntDir(), _fineIntBaseName, OutputUnitLabel::Unitless, "vrt"),
			fineIntDir());
	}
	void FineIntHandler::describeInPdf(MetadataPdf& pdf)
	{
		pdf.newPage();
		pdf.writePageTitle("Intensity");
		pdf.writeTextBlockWithWrap("Intensity is a measure of how bright a lidar return is. It is unitless, and the scale varies from sensor to sensor, "
			"so the values should not be compared between acquisitions. A large number of things can result in one lidar return having lower intensity than another: "
			"the larger the distance between the sensor and ground, the lower the intensity; lidar pulses which strike slopes will have "
			"some of their light scatter and not return to the sensor, lowering the intensity; and the reflectance of the object struck by the lidar pulse "
			"will effect the amount of light returned to the sensor. Importantly, if this lidar uses near infrared light (as is usual), then "
			"chlorophyll is very reflective, and live vegetation will have higher intensity than dead vegetation or the ground (on average).");
		pdf.blankLine();
		
		std::stringstream productDesc;
		productDesc << "To reduce filesize, the intensity layers have been tiled. ";
		productDesc << "The tiles have names like: " << getFullTileFilename("", _fineIntBaseName, OutputUnitLabel::Unitless, 0) << ". ";
		productDesc << "The filename indicates the row and column of the tile. The location of each tile can be viewed in the file TileLayout.shp in the Layout directory. ";
		productDesc << "A companion " << getFullFilename("", _fineIntBaseName, OutputUnitLabel::Unitless, "vrt").string()
			<< " file is also written; opening it in QGIS or ArcGIS loads all tiles as a single seamless layer.";
		pdf.writeTextBlockWithWrap(productDesc.str());
		pdf.blankLine();
		productDesc.clear();
		productDesc.str("");

		productDesc << "The value of each cell is the mean intensity of the lidar returns that fall within that cell. ";
		if (_getter->fineIntCanopyCutoff() > -10000) {
			productDesc << "Returns less than " << pdf.numberWithUnits(_getter->fineIntCanopyCutoff(), _getter->unitSingular(), _getter->unitPlural());
			productDesc << " above the ground were ignored. This is usually to exclude the ground from the values, but if this is set high enough, it may ";
			productDesc << "exclude shrubs or some trees as well. ";
		}
		std::string cellsize = pdf.numberWithUnits(
			_getter->outUnits().convertOneToThis(_getter->fineIntAlign()->xres(),
				_getter->fineIntAlign()->crs().getXYLinearUnits()),
			_getter->unitSingular(),
			_getter->unitPlural());
		productDesc << "The cellsize of the intensity rasters is " << cellsize << ".";
		pdf.writeTextBlockWithWrap(productDesc.str());
	}
	std::filesystem::path FineIntHandler::fineIntDir() const
	{
		return parentDir() / "Intensity";
	}
	std::filesystem::path FineIntHandler::fineIntTempDir() const
	{
		return tempDir() / "Intensity";
	}
}