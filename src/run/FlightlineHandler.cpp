#include"run_pch.hpp"
#include"FlightlineHandler.hpp"
#include"LazuliController.hpp"
#include"..\parameters\LazuliParameters.hpp"
#include"..\utils\MetadataPdf.hpp"

#include<ogrsf_frmts.h>
#include<cpl_error.h>

#include<algorithm>
#include<cmath>

namespace lazuli {

	HANDLER_REGISTER_DEFINITION(FlightlineHandler);

	FlightlineHandler::FlightlineHandler(ParamGetter* p) : ProductHandler(p)
	{
		_getter = p;
	}

	void FlightlineHandler::reset()
	{
		// std::mutex inside the handler blocks copy/move-assignment, so
		// re-initialize members explicitly instead of "*this = FlightlineHandler(...)".
		_accumulators.clear();
		_gpkgFile.clear();
		_xyToMeters = 1.0;
		_featuresWritten = 0;
		_sourcesWithoutGpsTime = 0;
	}

	bool FlightlineHandler::doThisProduct()
	{
		return _getter->doFlightlineVector();
	}

	std::string FlightlineHandler::name()
	{
		return "Flightline Vector Layer";
	}

	std::filesystem::path FlightlineHandler::flightlineDir() const
	{
		return parentDir() / "Flightlines";
	}

	void FlightlineHandler::prepareForRun()
	{
		namespace fs = std::filesystem;
		if (!doThisProduct()) return;
		fs::create_directories(flightlineDir());
		_gpkgFile = flightlineDir() / "flightlines.gpkg";

		// Cache the factor that converts output-CRS XY linear units to meters,
		// so centerline-length and decimation distances are reported in meters.
		const auto xyUnit = _getter->fullExtent().crs().getXYLinearUnits()
			.value_or(linearUnitPresets::unknownLinear);
		_xyToMeters = linearUnitPresets::meter.convertOneToThis(1.0, xyUnit);
	}

	void FlightlineHandler::handlePoints(const std::span<LasPoint>& points, const Extent& e, size_t index)
	{
		if (!doThisProduct()) return;

		std::lock_guard<std::mutex> lock(_mut);
		for (const LasPoint& p : points) {
			// Only first returns drive the centerline; later returns are within the
			// same pulse footprint and add nothing to flight-path geometry.
			if (p.returnNumber != 1) continue;

			auto& slot = _accumulators[p.pointSourceID];
			if (!slot) slot = std::make_unique<Accumulator>();
			Accumulator& a = *slot;

			a.pointCount++;
			a.minX = std::min(a.minX, p.x);
			a.maxX = std::max(a.maxX, p.x);
			a.minY = std::min(a.minY, p.y);
			a.maxY = std::max(a.maxY, p.y);
			if (p.gpsTime != 0.0) {
				a.anyGpsTime = true;
				a.minTime = std::min(a.minTime, p.gpsTime);
				a.maxTime = std::max(a.maxTime, p.gpsTime);
			}

			// Thin: retain one sample per N first returns.
			if ((a.pointCount - 1) % kThinN == 0) {
				a.retained.push_back({ p.x, p.y, p.gpsTime });
			}
		}
	}

	void FlightlineHandler::finishLasFile(const Extent& e, size_t index) {}
	void FlightlineHandler::handleDem(const Raster<coord_t>& dem, size_t index) {}
	void FlightlineHandler::handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile) {}

	// Andrew's monotone chain — returns vertices of the convex hull in CCW order,
	// with the first vertex repeated at the end so the result can be passed
	// directly to OGRLinearRing.
	static std::vector<FlightlineHandler::Sample> convexHullMonotone(
		std::vector<FlightlineHandler::Sample> pts)
	{
		using Sample = FlightlineHandler::Sample;
		const size_t n = pts.size();
		if (n < 3) return pts;

		std::sort(pts.begin(), pts.end(), [](const Sample& a, const Sample& b) {
			return a.x < b.x || (a.x == b.x && a.y < b.y);
		});

		auto cross = [](const Sample& O, const Sample& A, const Sample& B) -> double {
			return (A.x - O.x) * (B.y - O.y) - (A.y - O.y) * (B.x - O.x);
		};

		std::vector<Sample> hull;
		hull.reserve(2 * n);

		// Lower hull.
		for (const auto& p : pts) {
			while (hull.size() >= 2 && cross(hull[hull.size() - 2], hull.back(), p) <= 0.0) {
				hull.pop_back();
			}
			hull.push_back(p);
		}
		// Upper hull.
		const size_t lowerEnd = hull.size() + 1;
		for (auto it = pts.rbegin(); it != pts.rend(); ++it) {
			while (hull.size() >= lowerEnd && cross(hull[hull.size() - 2], hull.back(), *it) <= 0.0) {
				hull.pop_back();
			}
			hull.push_back(*it);
		}
		// Last point equals the first; OGRLinearRing requires the closing vertex
		// but we keep it here so callers can pass the buffer through as-is.
		return hull;
	}

	// Shoelace area for the closed ring produced by convexHullMonotone.
	static double polygonArea(const std::vector<FlightlineHandler::Sample>& ring)
	{
		if (ring.size() < 4) return 0.0;
		double a = 0.0;
		for (size_t i = 0; i + 1 < ring.size(); ++i) {
			a += ring[i].x * ring[i + 1].y - ring[i + 1].x * ring[i].y;
		}
		return std::abs(a) * 0.5;
	}

	// Apply a moving-median XY smoother in a +/- (window/2) GPS-time window.
	// Operates on samples already sorted by t. Median is computed on a copy of
	// the window so successive medians cost O(window log window) but window is
	// tiny in practice (a half-second of flight typically covers a handful of
	// retained samples after thinning).
	static std::vector<FlightlineHandler::Sample> movingMedian(
		const std::vector<FlightlineHandler::Sample>& samples, double halfWindowSec)
	{
		using Sample = FlightlineHandler::Sample;
		std::vector<Sample> out;
		out.reserve(samples.size());
		const size_t n = samples.size();
		size_t lo = 0;
		size_t hi = 0;
		std::vector<coord_t> bufX;
		std::vector<coord_t> bufY;
		for (size_t i = 0; i < n; ++i) {
			const double t = samples[i].t;
			while (lo < i && samples[lo].t < t - halfWindowSec) ++lo;
			while (hi < n && samples[hi].t <= t + halfWindowSec) ++hi;
			bufX.clear();
			bufY.clear();
			for (size_t k = lo; k < hi; ++k) {
				bufX.push_back(samples[k].x);
				bufY.push_back(samples[k].y);
			}
			const size_t mid = bufX.size() / 2;
			std::nth_element(bufX.begin(), bufX.begin() + mid, bufX.end());
			std::nth_element(bufY.begin(), bufY.begin() + mid, bufY.end());
			out.push_back({ bufX[mid], bufY[mid], t });
		}
		return out;
	}

	// Decimate along-track to roughly one vertex per `stepXyUnits` of cumulative
	// 2D distance. Always retains the first and last samples.
	static std::vector<FlightlineHandler::Sample> decimateByDistance(
		const std::vector<FlightlineHandler::Sample>& samples, coord_t stepXyUnits)
	{
		using Sample = FlightlineHandler::Sample;
		std::vector<Sample> out;
		if (samples.empty()) return out;
		out.push_back(samples.front());
		coord_t accum = 0.0;
		for (size_t i = 1; i < samples.size(); ++i) {
			const coord_t dx = samples[i].x - samples[i - 1].x;
			const coord_t dy = samples[i].y - samples[i - 1].y;
			accum += std::sqrt(dx * dx + dy * dy);
			if (accum >= stepXyUnits) {
				out.push_back(samples[i]);
				accum = 0.0;
			}
		}
		if (out.size() < 2 || (out.back().x != samples.back().x || out.back().y != samples.back().y)) {
			out.push_back(samples.back());
		}
		return out;
	}

	void FlightlineHandler::cleanup()
	{
		if (!doThisProduct()) return;
		if (_accumulators.empty()) return;

		LazuliLogger& log = LazuliLogger::getLogger();
		log.setProgress("Writing flightline vector layer");

		// Open the GeoPackage.
		CPLPushErrorHandler(CPLQuietErrorHandler);
		GDALAllRegister();
		GDALDriver* driver = GetGDALDriverManager()->GetDriverByName("GPKG");
		if (!driver) {
			CPLPopErrorHandler();
			log.logWarning("GDAL GPKG driver not available — flightlines.gpkg will not be written.");
			return;
		}
		if (std::filesystem::exists(_gpkgFile)) {
			std::error_code ec;
			std::filesystem::remove(_gpkgFile, ec);
		}
		GDALDataset* ds = driver->Create(_gpkgFile.string().c_str(), 0, 0, 0, GDT_Unknown, nullptr);
		if (!ds) {
			CPLPopErrorHandler();
			log.logWarning("Could not create flightline GeoPackage at: " + _gpkgFile.string());
			return;
		}
		CPLPopErrorHandler();

		// Build OGRSpatialReference from output CRS.
		OGRSpatialReference* srsPtr = nullptr;
		OGRSpatialReference srs;
		std::string wkt = _getter->fullExtent().crs().getCompleteWKT();
		if (!wkt.empty()) {
			const char* wktC = wkt.c_str();
			if (srs.importFromWkt(&wktC) == OGRERR_NONE) {
				srs.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
				srsPtr = &srs;
			}
		}

		// Both layers share the same attribute schema.
		auto addAttributeFields = [](OGRLayer* layer) {
			OGRFieldDefn fSource("source_id", OFTInteger);
			OGRFieldDefn fN("n_points", OFTInteger64);
			OGRFieldDefn fT0("gps_time_start", OFTReal);
			OGRFieldDefn fT1("gps_time_end", OFTReal);
			OGRFieldDefn fLen("centerline_length_m", OFTReal);
			OGRFieldDefn fArea("hull_area_m2", OFTReal);
			layer->CreateField(&fSource);
			layer->CreateField(&fN);
			layer->CreateField(&fT0);
			layer->CreateField(&fT1);
			layer->CreateField(&fLen);
			layer->CreateField(&fArea);
		};

		OGRLayer* centerLayer = ds->CreateLayer("centerlines", srsPtr, wkbMultiLineString, nullptr);
		OGRLayer* extentLayer = ds->CreateLayer("extents", srsPtr, wkbPolygon, nullptr);
		if (!centerLayer || !extentLayer) {
			log.logWarning("Failed to create flightline GPKG layers.");
			GDALClose(ds);
			return;
		}
		addAttributeFields(centerLayer);
		addAttributeFields(extentLayer);

		// xy-units -> meters; used to compute decimation step + report length in meters.
		const double areaUnitToM2 = _xyToMeters * _xyToMeters;
		const coord_t decimationStep = (_xyToMeters > 0.0)
			? static_cast<coord_t>(kDecimationDistMeters / _xyToMeters)
			: static_cast<coord_t>(kDecimationDistMeters);

		// Emit one feature per source ID on each layer.
		for (auto& kv : _accumulators) {
			const uint16_t sourceId = kv.first;
			Accumulator& a = *kv.second;
			if (a.retained.empty()) continue;

			// --- Extent: convex hull of retained samples ---
			std::vector<Sample> hull = convexHullMonotone(a.retained);
			const double hullAreaM2 = polygonArea(hull) * areaUnitToM2;

			OGRLinearRing ring;
			if (hull.size() >= 3) {
				for (const auto& s : hull) {
					ring.addPoint(s.x, s.y);
				}
				// Ensure ring is closed.
				if (hull.front().x != hull.back().x || hull.front().y != hull.back().y) {
					ring.addPoint(hull.front().x, hull.front().y);
				}
			}
			else if (!hull.empty()) {
				// Degenerate flightline (one or two samples): emit a tiny square so
				// the feature still has a valid geometry. Better than dropping it.
				const coord_t eps = static_cast<coord_t>(0.5 / std::max(_xyToMeters, 0.001));
				const coord_t cx = hull.front().x;
				const coord_t cy = hull.front().y;
				ring.addPoint(cx - eps, cy - eps);
				ring.addPoint(cx - eps, cy + eps);
				ring.addPoint(cx + eps, cy + eps);
				ring.addPoint(cx + eps, cy - eps);
				ring.addPoint(cx - eps, cy - eps);
			}
			OGRPolygon poly;
			if (ring.getNumPoints() >= 4) poly.addRing(&ring);

			// --- Centerline ---
			// Skip the time-ordered smoothing if no GPS time was available.
			std::vector<Sample> centerline;
			double centerlineLengthM = 0.0;
			if (a.anyGpsTime) {
				std::vector<Sample> sorted = a.retained;
				std::sort(sorted.begin(), sorted.end(), [](const Sample& x, const Sample& y) {
					return x.t < y.t;
				});
				std::vector<Sample> smoothed = movingMedian(sorted, kSmoothingWindowSec * 0.5);
				centerline = decimateByDistance(smoothed, decimationStep);
				for (size_t i = 1; i < centerline.size(); ++i) {
					const coord_t dx = centerline[i].x - centerline[i - 1].x;
					const coord_t dy = centerline[i].y - centerline[i - 1].y;
					centerlineLengthM += std::sqrt(dx * dx + dy * dy) * _xyToMeters;
				}
			}
			else {
				_sourcesWithoutGpsTime++;
			}

			OGRMultiLineString mls;
			if (centerline.size() >= 2) {
				OGRLineString ls;
				for (const auto& s : centerline) {
					ls.addPoint(s.x, s.y);
				}
				mls.addGeometry(&ls);
			}

			// Write extent feature.
			{
				OGRFeature* feat = OGRFeature::CreateFeature(extentLayer->GetLayerDefn());
				if (feat) {
					if (poly.getExteriorRing() != nullptr) feat->SetGeometry(&poly);
					feat->SetField("source_id", static_cast<int>(sourceId));
					feat->SetField("n_points", static_cast<GIntBig>(a.pointCount));
					feat->SetField("gps_time_start", a.anyGpsTime ? a.minTime : 0.0);
					feat->SetField("gps_time_end", a.anyGpsTime ? a.maxTime : 0.0);
					feat->SetField("centerline_length_m", centerlineLengthM);
					feat->SetField("hull_area_m2", hullAreaM2);
					extentLayer->CreateFeature(feat);
					OGRFeature::DestroyFeature(feat);
				}
			}
			// Write centerline feature (always, even if empty geometry — keeps
			// 1:1 row alignment with extents for downstream joins).
			{
				OGRFeature* feat = OGRFeature::CreateFeature(centerLayer->GetLayerDefn());
				if (feat) {
					if (mls.getNumGeometries() > 0) feat->SetGeometry(&mls);
					feat->SetField("source_id", static_cast<int>(sourceId));
					feat->SetField("n_points", static_cast<GIntBig>(a.pointCount));
					feat->SetField("gps_time_start", a.anyGpsTime ? a.minTime : 0.0);
					feat->SetField("gps_time_end", a.anyGpsTime ? a.maxTime : 0.0);
					feat->SetField("centerline_length_m", centerlineLengthM);
					feat->SetField("hull_area_m2", hullAreaM2);
					centerLayer->CreateFeature(feat);
					OGRFeature::DestroyFeature(feat);
				}
			}
			_featuresWritten++;
		}

		GDALClose(ds);

		log.logMessage("Flightline vector layer: " + std::to_string(_featuresWritten)
			+ " source IDs written to " + _gpkgFile.filename().string());
		if (_sourcesWithoutGpsTime > 0) {
			log.logMessage("Flightlines: " + std::to_string(_sourcesWithoutGpsTime)
				+ " source ID(s) had no GPS time (LAS point format 0 or 2); "
				+ "extents emitted without centerlines.");
		}
	}

	void FlightlineHandler::describeInPdf(MetadataPdf& pdf)
	{
		if (!doThisProduct()) return;

		pdf.newPage();
		pdf.writePageTitle("Flightline Vector Layer");

		std::stringstream s;
		s << "This section is produced by Lazuli's flightline vector pipeline (Cat 34). "
		  << "The file " << _gpkgFile.filename().string() << " contains two layers, "
		  << "centerlines and extents, with one feature per LAS pointSourceID. "
		  << "Total features written: " << _featuresWritten << ". ";
		if (_sourcesWithoutGpsTime > 0) {
			s << _sourcesWithoutGpsTime << " source ID(s) had no GPS time (LAS point format 0 or 2) and "
			  << "received an extent polygon but no centerline geometry. ";
		}
		s << "Centerlines are derived from a moving-median XY smoothing (0.5 s window) "
		  << "of thinned first returns ordered by GPS time, then decimated to roughly "
		  << "every 100 m of along-track distance. Extents are the convex hull of the "
		  << "same thinned samples.";
		pdf.writeTextBlockWithWrap(s.str());
	}
}
