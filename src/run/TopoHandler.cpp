#include"run_pch.hpp"
#include"TopoHandler.hpp"
#include"LazuliController.hpp"
#include"..\parameters\LazuliParameters.hpp"
#include"..\utils\VrtWriter.hpp"
#include"..\utils\DiagnosticGeopackage.hpp"
#include<atomic>
#include<thread>

namespace lazuli {

	HANDLER_REGISTER_DEFINITION(TopoHandler);
	void TopoHandler::reset()
	{
		*this = TopoHandler(_getter);
	}

	bool TopoHandler::doThisProduct()
	{
		return _getter->doTopo();
	}

	std::string TopoHandler::name()
	{
		return "Topo";
	}

	TopoHandler::TopoHandler(ParamGetter* p) : ProductHandler(p)
	{
		_getter = p;
	}
	void TopoHandler::prepareForRun()
	{
		tryRemove(topoDir());

		merger = std::make_unique<ElevMerger>(_getter);

		using oul = OutputUnitLabel;
		if (_getter->useRadians()) {
			_topoMetrics.emplace_back("Slope", viewSlopeRadians<metric_t, coord_t>, oul::Radian,
				"The slope of the terrain, calculated on a 3x3 window around each pixel. The units are radians.");
			_topoMetrics.emplace_back("Aspect", viewAspectRadians<metric_t, coord_t>, oul::Radian,
				"The aspect of the terrain, calculated on a 3x3 window around each pixel. The units are radians."
				"A value near 0 or 2pi indicated a northward-facing slope, and it continues clockwise, so pi/2 is east, pi is south, and 3pi/2 is west.");
		}
		else {
			_topoMetrics.emplace_back("Slope", viewSlopeDegrees<metric_t, coord_t>, oul::Degree,
				"The slope of the terrain, calculated on a 3x3 window around each pixel. The units are degrees.");
			_topoMetrics.emplace_back("Aspect", viewAspectDegrees<metric_t, coord_t>, oul::Degree,
				"The aspect of the terrain, calculated on a 3x3 window around each pixel. The units are degrees."
				"A value near 0 or 360 indicated a northward-facing slope, and it continues clockwise, so 90 is east, 180 is south, and 270 is west.");
		}

		_topoMetrics.emplace_back("Curvature", viewCurvature<metric_t, coord_t>, oul::Unitless,
			"The overall curvature of the terrain. Ranges from 0 (nearly flat) to 100 (extremely curved).");
		_topoMetrics.emplace_back("ProfileCurvature", viewProfileCurvature<metric_t, coord_t>, oul::Unitless,
			"The curvature of the terrain in the direction of the slope. Ranges from 0 (flat) to 100 (extremely curved)");
		_topoMetrics.emplace_back("PlanCurvature", viewPlanCurvature<metric_t, coord_t>, oul::Unitless,
			"The curvature of the terrain perpindicular to the direction of the slope. Ranges from 0 (flat) to 100 (extremely curved).");
		// Coordinates come from the full metric grid, so that they are the same in every block
		auto latitudes = std::make_shared<LatitudeFinder>(*_getter->metricAlign());
		std::shared_ptr<Alignment> fullAlign = _getter->metricAlign();
		TopoFunc sri = [latitudes, fullAlign](const CropView<coord_t>& in) -> xtl::xoptional<metric_t> {
			if (in.ncell() < 9) {
				return xtl::missing<metric_t>();
			}
			const coord_t x = fullAlign->xFromColUnsafe(fullAlign->colFromXUnsafe(in.xFromCell(4)));
			const coord_t y = fullAlign->yFromRowUnsafe(fullAlign->rowFromYUnsafe(in.yFromCell(4)));
			return viewSRI<metric_t, coord_t>(in, latitudes->latitudeRadians(x, y));
		};
		_topoMetrics.emplace_back("SolarRadiationIndex", sri, oul::Unitless,
			"An index of how much sunlight each pixel receives, based on its slope, aspect, and latitude. Ranges from 0 (very little) to 2 (a lot).");

		std::stringstream triss;
		triss << "A measure of how rugged the terrain is. Values below 100 meters (330 feet) indicate relative flatness. "
			<< "Values above 500 meters(1600 feet) indicate very rough terrain. The units are " << _getter->unitPlural() << ".";
			_topoMetrics.emplace_back("TopoRuggednessIndex", viewTRI<metric_t, coord_t>, oul::Default,
				triss.str());


		std::stringstream ss;
		ss << "The topographic position index (TPI) is a measure of the difference between the elevation at each pixel and the mean eleveation "
			"a certain radius away. A positive value indicates that the pixel is higher elevation than its surroundings, and is perhaps on a ridgetop. "
			"A negative value indicates a valley bottom. A value near 0 indicates either flat terrain, or a mid-slope position. The units are ";
		ss << _getter->unitPlural() << ".";

		_topoRadiusMetrics.emplace_back("TopoPositionIndex", topoPosIndex, oul::Default, 
			ss.str());
	}
	void TopoHandler::handlePoints(const std::span<LasPoint>& points, const Extent& e, size_t index)
	{
	}
	void TopoHandler::finishLasFile(const Extent& e, size_t index)
	{
	}
	void TopoHandler::handleDem(const Raster<coord_t>& dem, size_t index)
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		log.beginVerboseBenchmarkTimer("Calculating mean elevation");
		merger->addRaster(dem);
		log.endVerboseBenchmarkTimer("Calculating mean elevation");
	}
	void TopoHandler::handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile)
	{
	}
	template<class T>
	Raster<T> TopoHandler::_keepWindow(Raster<T>&& r) const
	{
		const GridWindow& window = _getter->metricWindow();
		if (window.isWhole) {
			return std::move(r);
		}
		const GridWindow computed = _getter->topoWindow();
		Raster<T> out{ window.align };
		for (rowcol_t row = 0; row < out.nrow(); ++row) {
			for (rowcol_t col = 0; col < out.ncol(); ++col) {
				auto from = r.atRCUnsafe(row + window.firstRow - computed.firstRow, col + window.firstCol - computed.firstCol);
				auto to = out.atRCUnsafe(row, col);
				to.has_value() = from.has_value();
				to.value() = from.value();
			}
		}
		return out;
	}
	void TopoHandler::cleanup()
	{
		Raster<coord_t> elev = merger->meanElev();

		std::string metricsWritten = "MeanElevation";
		{
			Raster<coord_t> written = _keepWindow(Raster<coord_t>(elev));
			writeRasterLogErrors(getFullFilename(topoDir(), "MeanElevation", OutputUnitLabel::Default), written);
		}

		LazuliLogger& log = LazuliLogger::getLogger();

		// Topo metrics are independent (each reads the shared elev/buffered rasters read-only and
		// writes its own output file), so compute them in parallel instead of one-at-a-time. This
		// phase was fully single-threaded and on a large extent the big-window radius metrics
		// (e.g. 2000m TPI) dominated wall time. Build a flat task list and fan it out over the
		// worker threads with the same grab-next-index pattern used elsewhere.
		Extent unbuffered = (Extent)elev;
		Raster<coord_t> buffered = _getter->bufferedElev(elev);
		const auto& radii = _getter->topoWindows();
		const auto& radiusNames = _getter->topoWindowNames();

		struct TopoTask { bool isRadius; size_t metricIdx; size_t radiusIdx; };
		std::vector<TopoTask> tasks;
		for (size_t m = 0; m < _topoMetrics.size(); ++m) tasks.push_back({ false, m, 0 });
		for (size_t m = 0; m < _topoRadiusMetrics.size(); ++m)
			for (size_t i = 0; i < radii.size(); ++i) tasks.push_back({ true, m, i });

		log.setProgress("Calculating Topography", (int)tasks.size());

		auto runTask = [&](const TopoTask& t) {
			if (!t.isRadius) {
				TopoMetric& metric = _topoMetrics[t.metricIdx];
				Raster<metric_t> r = _keepWindow(focal<metric_t, coord_t>(elev, 3, metric.fun));
				writeRasterLogErrors(getFullFilename(topoDir(), metric.name, metric.unit), r);
			}
			else {
				TopoRadiusMetric& metric = _topoRadiusMetrics[t.metricIdx];
				Raster<metric_t> r = metric.fun(buffered, radii[t.radiusIdx], unbuffered);
				if (r.ncell() != elev.ncell()) {
					r = cropRaster(r, elev, SnapType::near);
				}
				if (r.ncell() != elev.ncell()) {
					r = extendRaster(r, elev, SnapType::near);
				}
				r.mask(elev);
				r = _keepWindow(std::move(r));
				std::string fullName = metric.name + "_" + radiusNames[t.radiusIdx];
				writeRasterLogErrors(getFullFilename(topoDir(), fullName, metric.unit), r);
			}
		};

		std::atomic<size_t> nextTask{ 0 };
		std::atomic_bool isOutOfMemory{ false };
		int nThreads = (std::max)(1, _getter->nThread());
		std::vector<std::thread> topoThreads;
		for (int t = 0; t < nThreads; ++t) {
			topoThreads.emplace_back([&]() {
				for (size_t idx = nextTask.fetch_add(1); idx < tasks.size(); idx = nextTask.fetch_add(1)) {
					// an error that leaves a thread would end the whole program
					try {
						runTask(tasks[idx]);
					}
					catch (const std::bad_alloc&) {
						isOutOfMemory = true;
						return;
					}
					catch (const std::exception& e) {
						const TopoTask& task = tasks[idx];
						const std::string metricName = task.isRadius ? _topoRadiusMetrics[task.metricIdx].name : _topoMetrics[task.metricIdx].name;
						LazuliLogger::getLogger().countOutputFailure("Topography metric " + metricName + " failed: " + e.what());
					}
					LazuliLogger::getLogger().incrementTask();
				}
			});
		}
		for (std::thread& th : topoThreads) th.join();
		if (isOutOfMemory) {
			throw std::bad_alloc();
		}

		// Output names recorded deterministically (parallel compute order is nondeterministic).
		for (const TopoMetric& metric : _topoMetrics) metricsWritten += "," + metric.name;
		for (const TopoRadiusMetric& metric : _topoRadiusMetrics)
			for (const std::string& rn : radiusNames) metricsWritten += "," + metric.name + "_" + rn;

		// 7G: multiband VRT stacking all topo metrics into one file
		{
			std::vector<std::pair<std::string, std::filesystem::path>> bands;
			bands.emplace_back("MeanElevation", getFullFilename(topoDir(), "MeanElevation", OutputUnitLabel::Default));
			for (const auto& m : _topoMetrics) {
				bands.emplace_back(m.name, getFullFilename(topoDir(), m.name, m.unit));
			}
			auto& radiusNames = _getter->topoWindowNames();
			for (const auto& m : _topoRadiusMetrics) {
				for (const auto& rn : radiusNames) {
					std::string fullName = m.name + "_" + rn;
					bands.emplace_back(fullName, getFullFilename(topoDir(), fullName, m.unit));
				}
			}
			VrtWriter::writeMultibandVrt(topoDir() / "TopoMetrics.vrt", bands);
		}

		DiagnosticGeopackage::get().addTopoMetricsEntry(topoDir(), metricsWritten);
	}
	void TopoHandler::describeInPdf(MetadataPdf& pdf)
	{
		pdf.newPage();
		pdf.writePageTitle("Topographic Metrics");

		pdf.writeTextBlockWithWrap("A TopoMetrics.vrt file is written in the Topography directory; "
			"opening it in QGIS or ArcGIS loads every topo metric (MeanElevation, Slope, Aspect, "
			"curvature variants, TRI, SRI, and each configured radius of TopoPositionIndex) "
			"as a band of a single raster for easy comparison.");
		pdf.blankLine();

		pdf.writeSubsectionTitle(getFullFilename("", "MeanElevation", OutputUnitLabel::Default).string());
		std::stringstream elevss;
		elevss << "The mean elevation in each pixel. The units are " << _getter->unitPlural() << ".";
		pdf.writeTextBlockWithWrap(elevss.str());
		
		for (TopoMetric& metric : _topoMetrics) {
			pdf.writeSubsectionTitle(getFullFilename("", metric.name, metric.unit).string());
			pdf.writeTextBlockWithWrap(metric.pdfDesc);
		}

		pdf.writeSubsectionTitle("Radius-based Metrics");
		pdf.writeTextBlockWithWrap("Some metrics are calculated on a variety of scales, specified by the user. The following radii were used in this run:");
		for (const std::string& s : _getter->topoWindowNames()) {
			pdf.writeTextBlockWithWrap(s);
		}
		
		for (TopoRadiusMetric& metric : _topoRadiusMetrics) {
			pdf.writeSubsectionTitle(getFullFilename("", metric.name + "_XX" + _getter->unitPlural(), metric.unit).string());
			pdf.writeTextBlockWithWrap(metric.pdfDesc);
		}
	}
	std::filesystem::path TopoHandler::topoDir() const
	{
		return parentDir() / "Topography";
	}

	TopoHandler::TopoMetric::TopoMetric(const std::string& name, TopoFunc fun, OutputUnitLabel unit, const std::string& pdfDesc)
		: name(name), fun(fun), unit(unit), pdfDesc(pdfDesc)
	{
	}
	TopoHandler::TopoRadiusMetric::TopoRadiusMetric(const std::string& name, TopoRadiusFunc fun, OutputUnitLabel unit, const std::string& pdfDesc)
		: name(name), fun(fun), unit(unit), pdfDesc(pdfDesc)
	{
	}
	void TopoHandler::ElevMergerRasterCell::addRaster(const Raster<coord_t>& dtm, const Extent& thisCell)
	{
		if (anyData && !miniRaster) {
			//should be an inaccessible branch if upstream functions do what they ought to
			return;
		}
		if (!anyData) {
			//set up
			Alignment a = extendAlignment(dtm, thisCell, SnapType::near);
			a = cropAlignment(a, thisCell, SnapType::near);
			miniRaster = std::make_unique<Raster<coord_t>>(a);
			anyData = true;
		}

		for (cell_t dtmCell : CellIterator(dtm, *miniRaster, SnapType::near)) {

			if (!dtm[dtmCell].has_value()) {
				continue;
			}

			coord_t x = dtm.xFromCell(dtmCell);
			coord_t y = dtm.yFromCell(dtmCell);

			cell_t miniCell = miniRaster->cellFromXYUnsafe(x, y);
			if (miniRaster->atCellUnsafe(miniCell).has_value()) {
				continue;
			}

			miniRaster->atCellUnsafe(miniCell).has_value() = true;
			miniRaster->atCellUnsafe(miniCell).value() = dtm[dtmCell].value();
		}

		//if the raster is full, cache the mean and dealloc early
		coord_t numerator = 0;
		coord_t denominator = 0;
		for (cell_t cell : CellIterator(*miniRaster)) {
			if (!miniRaster->atCellUnsafe(cell).has_value()) {
				return;
			}
			numerator += miniRaster->atCellUnsafe(cell).value();
			denominator++;
		}
		finishedMean.value() = numerator / denominator;
		finishedMean.has_value() = true;
		miniRaster.reset(nullptr);

	}
	xtl::xoptional<coord_t> TopoHandler::ElevMergerRasterCell::reportMeanAndDealloc()
	{
		if (!anyData) {
			return xtl::missing<coord_t>();
		}
		if (anyData && !miniRaster) {
			return finishedMean;
		}

		coord_t numerator = 0;
		coord_t denominator = 0;
		for (cell_t cell : CellIterator(*miniRaster)) {
			if (!miniRaster->atCellUnsafe(cell).has_value()) {
				continue;
			}
			numerator += miniRaster->atCellUnsafe(cell).value();
			denominator++;
		}
		miniRaster.reset(nullptr);
		if (denominator == 0) {
			return xtl::missing<coord_t>();
		}
		finishedMean.has_value() = true;
		finishedMean.value() = numerator / denominator;
		return finishedMean;
	}
	TopoHandler::ElevMerger::ElevMerger(TopoHandler::ParamGetter* p) : window(p->topoWindow()), cells(window.align), getter(p)
	{
	}
	void TopoHandler::ElevMerger::addRaster(const Raster<coord_t>& dtm)
	{
		const Alignment& fullAlign = *getter->metricAlign();
		for (cell_t fullCell : CellIterator(fullAlign, dtm, SnapType::out)) {
			const cell_t cell = window.cellFromFullRowCol(fullAlign.rowFromCellUnsafe(fullCell), fullAlign.colFromCellUnsafe(fullCell));
			if (cell < 0) {
				continue;
			}
			std::scoped_lock<std::mutex> lock{ getter->cellMutex(cell) };
			cells[cell].value().addRaster(dtm, fullAlign.extentFromCell(fullCell));
		}
	}
	Raster<coord_t> TopoHandler::ElevMerger::meanElev()
	{
		Raster<coord_t> meanElev = Raster<coord_t>((Alignment)cells);
		for (cell_t cell : CellIterator(meanElev)) {
			auto v = cells[cell].value().reportMeanAndDealloc();
			meanElev[cell].has_value() = v.has_value();
			meanElev[cell].value() = v.value();
		}
		return meanElev;
	}
}