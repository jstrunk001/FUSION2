#include"param_pch.hpp"
#include"AoIParameter.hpp"
#include"ParameterGetter.hpp"
#include"RecentDirs.hpp"

// GDAL/OGR — only needed in this translation unit
#pragma warning(push)
#pragma warning(disable : 4251 26812)
#include<gdal_priv.h>
#include<ogrsf_frmts.h>
#include<cpl_error.h>
#pragma warning(pop)

namespace lazuli {

	LAZULI_PARAMETER_REGISTER_DEFINE(AoIParameter);
	void AoIParameter::reset()
	{
		// Cannot use copy-assignment because std::mutex is non-copyable.
		// Destroy vector geometries, then reconstruct the parameter state in-place.
		_destroyVectorGeoms();
		_runPrepared = false;
		_errorMessage.clear();
		_typeRadio = RadioSelect<AoITypeDecider, AoIType>{ "Area of Interest:","aoi" };
		_specifyManually = RadioBoolean{ "","Specify Manually","Specify From File" };
		_extentXMin = NumericTextBox{ "Min X","aoixmin",0 };
		_extentXMax = NumericTextBox{ "Max X","aoixmax",0 };
		_extentYMin = NumericTextBox{ "Min Y","aoiymin",0 };
		_extentYMax = NumericTextBox{ "Max Y","aoiymax",0 };
		_extentCRS = CRSInput{ "CRS","aoicrs","Same as Output" };
		_extentFile.clear();
		_extentFilter.reset();
		_vectorFile = FileSelectButton{ "AOI Vector File","aoi-vector","Path to a polygon vector file (shapefile, GPKG, GDB, etc.) to use as the area of interest" };
		_bufferDist = NumericTextBoxWithUnits{ "Buffer distance","aoi-buffer",30,
			"Buffer the AOI polygon by this distance (in output units) before use. Default: 30 m / 100 ft" };
		_dropHoles = CheckBox{ "Drop interior holes","aoi-drop-holes","Remove interior rings (holes) from the AOI polygon" };
		_invertMask = CheckBox{ "Invert mask (process area outside polygon)","aoi-invert","Process the area outside the polygon instead of inside" };
		_clipOutputs = CheckBox{ "Clip output rasters to polygon boundary","aoi-clip","After processing, clip all raster outputs to the hard AOI polygon boundary" };
		_layerNames.clear();
		_selectedLayerIdx = 0;
		_selectedLayerName.clear();
		_lastScannedPath.clear();
		// Re-add the radio options that the constructor sets up
		_typeRadio.addOption("Process Full Area", (int)AoIType::None, AoIType::None);
		_typeRadio.addOption("Process Area in Rectangular Extent", (int)AoIType::Extent, AoIType::Extent);
		_typeRadio.addOption("Process Area in Polygon", (int)AoIType::Vector, AoIType::Vector);
		_typeRadio.addHelpText("On this tab, you can specify a subset of the data to process in this run.\n\n"
			"Full Area: Process all data. Do not subset it.\n\n"
			"Rectangular Extent: Specify a rectangle to process. Data outside that rectangle will be skipped. Note that if your processing job involves reprojection, the area processed might be somewhat larger than the extent you specify.\n\n"
			"Polygon: Specify a vector file (.shp) containing polygon data. Lidar data that doesn't fall within this polygon will be skipped. The process for checking which points fall within the polygon slows down processing considerably. "
			"Recommended only for small jobs.\n\n"
			"Raster: Specify a raster file (many supported formats). Lidar data that falls within NoData cells of the raster will be skipped. The process for checking which points fall within the raster slows down the processing considerably. "
			"Recommended only for small jobs.");
		_specifyManually.displayFalseFirst();
	}

	// ─── Public helpers (13G interface) ───────────────────────────────────────

	const std::vector<OGRGeometry*>& AoIParameter::aoiPolysNoBuf() const
	{
		return _aoiPolysNoBuf;
	}

	bool AoIParameter::doClip() const
	{
		return _clipOutputs.currentState();
	}

	// ─── Private helpers ──────────────────────────────────────────────────────

	void AoIParameter::_scanLayerNames()
	{
		const std::string path = _vectorFile.currentPath();
		if (path.empty() || path == _lastScannedPath) {
			return;
		}
		_layerNames.clear();
		_selectedLayerIdx = 0;
		_lastScannedPath = path;

		GDALAllRegister();
		GDALDataset* ds = static_cast<GDALDataset*>(
			GDALOpenEx(path.c_str(), GDAL_OF_VECTOR | GDAL_OF_READONLY, nullptr, nullptr, nullptr));
		if (!ds) return;

		for (int li = 0; li < ds->GetLayerCount(); ++li) {
			OGRLayer* layer = ds->GetLayer(li);
			if (!layer) continue;
			OGRwkbGeometryType gt = wkbFlatten(layer->GetGeomType());
			if (gt == wkbPolygon || gt == wkbMultiPolygon || gt == wkbUnknown) {
				// wkbUnknown layers may contain polygons — include them
				_layerNames.push_back(layer->GetName());
			}
		}
		GDALClose(ds);
	}

	void AoIParameter::_destroyVectorGeoms()
	{
		for (OGRGeometry* g : _aoiPolys)      OGRGeometryFactory::destroyGeometry(g);
		for (OGRGeometry* g : _aoiPolysNoBuf) OGRGeometryFactory::destroyGeometry(g);
		_aoiPolys.clear();
		_aoiVectorCrs = CoordRef();
		_aoiPolysNoBuf.clear();
		_aoiPolyTests.clear();
	}

	bool AoIParameter::_pointInRing(double x, double y,
		const std::vector<std::pair<double, double>>& ring)
	{
		bool inside = false;
		int n = static_cast<int>(ring.size());
		for (int i = 0, j = n - 1; i < n; j = i++) {
			double xi = ring[i].first,  yi = ring[i].second;
			double xj = ring[j].first,  yj = ring[j].second;
			if (((yi > y) != (yj > y)) &&
				(x < (xj - xi) * (y - yi) / (yj - yi) + xi)) {
				inside = !inside;
			}
		}
		return inside;
	}

	bool AoIParameter::_pointInAoiPoly(double x, double y, const AoiPoly& poly)
	{
		if (x < poly.xmin || x > poly.xmax || y < poly.ymin || y > poly.ymax)
			return false;
		if (!_pointInRing(x, y, poly.exterior))
			return false;
		for (const auto& hole : poly.holes) {
			if (_pointInRing(x, y, hole))
				return false;
		}
		return true;
	}

	bool AoIParameter::_prepareVectorAoi(LazuliLogger& log)
	{
		const std::string path = _vectorFile.currentPath();
		if (path.empty()) {
			log.logError("AOI Vector: no file specified.");
			return false;
		}

		GDALAllRegister();
		GDALDataset* ds = static_cast<GDALDataset*>(
			GDALOpenEx(path.c_str(), GDAL_OF_VECTOR | GDAL_OF_READONLY, nullptr, nullptr, nullptr));
		if (!ds) {
			log.logError("AOI Vector: could not open file: " + path);
			return false;
		}

		// Determine which layer(s) to read.
		// _selectedLayerName is set by either the GUI combo or the aoi-layer CLI option.
		// Empty = process all polygon-bearing layers (single-layer shapefile case).
		const bool useSingleLayer = !_selectedLayerName.empty();
		const std::string targetLayer = _selectedLayerName;

		// Collect all polygon geometries first, then cascade-union in one call.
		// Iterative Union() on many features is O(N²) and crashes on large tile grids.
		OGRSpatialReference* srcSrs = nullptr;
		std::vector<OGRGeometry*> geomParts;
		int featureCount = 0;

		for (int li = 0; li < ds->GetLayerCount(); ++li) {
			OGRLayer* layer = ds->GetLayer(li);
			if (!layer) continue;
			// Skip layers not selected when a specific layer is requested
			if (useSingleLayer && std::string(layer->GetName()) != targetLayer) continue;

			OGRFeature* feat;
			layer->ResetReading();
			while ((feat = layer->GetNextFeature()) != nullptr) {
				OGRGeometry* geom = feat->GetGeometryRef();
				if (!geom) {
					OGRFeature::DestroyFeature(feat);
					continue;
				}
				OGRwkbGeometryType gtype = wkbFlatten(geom->getGeometryType());
				if (gtype != wkbPolygon && gtype != wkbMultiPolygon) {
					OGRFeature::DestroyFeature(feat);
					continue;
				}

				// Grab CRS from first polygon feature
				if (!srcSrs && geom->getSpatialReference()) {
					srcSrs = geom->getSpatialReference()->Clone();
					std::string srcCrsName = "unknown";
					char* wktBuf = nullptr;
					if (srcSrs->exportToWkt(&wktBuf) == OGRERR_NONE && wktBuf) {
						srcCrsName = std::string(wktBuf).substr(0, 60);
						CPLFree(wktBuf);
					}
					log.logMessage("AOI Vector source CRS: " + srcCrsName);
				}

				++featureCount;
				geomParts.push_back(geom->clone());
				OGRFeature::DestroyFeature(feat);
			}
		}
		GDALClose(ds);

		if (geomParts.empty() || featureCount == 0) {
			log.logError("AOI Vector: no polygon features found in file: " + path);
			if (srcSrs) srcSrs->Release();
			return false;
		}
		log.logMessage("AOI Vector: loaded " + std::to_string(featureCount) + " feature(s) from " + path);

		// Set up reprojection to output CRS
		// Use userCrsSpecification() (reads user's explicit CRS choice directly from config)
		// rather than outputCrs() (which triggers AlignmentParameter::prepareForRun() →
		// LasFileParameter::prepareForRun() → overlapsAoI() → AoIParameter::prepareForRun()
		// — a circular dependency that deadlocks on _geomMutex).
		OGRSpatialReference* dstSrs = nullptr;
		const CoordRef& outCrsRef = parameterManager().userCrsSpecification();
		if (!outCrsRef.isEmpty()) {
			dstSrs = new OGRSpatialReference();
			if (dstSrs->importFromWkt(outCrsRef.getCompleteWKT().c_str()) != OGRERR_NONE) {
				log.logWarning("AOI Vector: could not parse output CRS WKT; skipping reprojection.");
				dstSrs->Release();
				dstSrs = nullptr;
			} else {
				dstSrs->SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
				if (srcSrs) srcSrs->SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
			}
		}

		coord_t buf = 0;
		{
			coord_t v = _bufferDist.getValueLogErrors();
			if (!std::isnan(v) && v > 0) buf = v;
		}

		// Record the CRS that _aoiPolys will be stored in (dstSrs if reprojected, else srcSrs)
		// so overlapsAoI() can transform across CRSs when inputs differ from the AOI CRS (ISSUE-016).
		if (dstSrs) {
			_aoiVectorCrs = outCrsRef;
		} else if (srcSrs) {
			_aoiVectorCrs = CoordRef(srcSrs);
		} else {
			_aoiVectorCrs = CoordRef();
		}

		// Process each polygon individually — never assemble into a MultiPolygon.
		// GEOS operations (Buffer, MakeValid, UnionCascaded) on MultiPolygons with
		// overlapping or shared-edge sub-polygons are unreliable and crash.
		// Instead store a flat vector<OGRGeometry*> and iterate it for all tests.
		int processedCount = 0;
		for (OGRGeometry* g : geomParts) {
			if (srcSrs && !g->getSpatialReference()) {
				g->assignSpatialReference(srcSrs);
			}
			if (dstSrs && g->transformTo(dstSrs) != OGRERR_NONE) {
				log.logWarning("AOI Vector: skipping feature that failed reprojection.");
				OGRGeometryFactory::destroyGeometry(g);
				continue;
			}

			// Flatten to individual OGRPolygons (handle Polygon and MultiPolygon source)
			std::vector<OGRGeometry*> parts;
			OGRwkbGeometryType gt = wkbFlatten(g->getGeometryType());
			if (gt == wkbPolygon) {
				parts.push_back(g->clone());
			} else if (gt == wkbMultiPolygon) {
				OGRMultiPolygon* mp = static_cast<OGRMultiPolygon*>(g);
				for (int pi = 0; pi < mp->getNumGeometries(); ++pi) {
					parts.push_back(mp->getGeometryRef(pi)->clone());
				}
			}
			OGRGeometryFactory::destroyGeometry(g);

			for (OGRGeometry* part : parts) {
				// 13C — drop holes
				if (_dropHoles.currentState()) {
					OGRPolygon* poly = static_cast<OGRPolygon*>(part);
					OGRLinearRing* ext = poly->getExteriorRing();
					if (ext) {
						OGRPolygon* noHoles = new OGRPolygon();
						noHoles->addRing(ext->clone());
						if (part->getSpatialReference()) {
							noHoles->assignSpatialReference(part->getSpatialReference());
						}
						OGRGeometryFactory::destroyGeometry(part);
						part = noHoles;
					}
				}

				// Store pre-buffer copy for clip (13G)
				_aoiPolysNoBuf.push_back(part->clone());

				// 13B — buffer individually and store for point tests
				if (buf > 0) {
					OGRGeometry* buffered = part->Buffer(buf);
					if (buffered && !buffered->IsEmpty()) {
						_aoiPolys.push_back(buffered);
					} else {
						if (buffered) OGRGeometryFactory::destroyGeometry(buffered);
						_aoiPolys.push_back(part->clone()); // fallback: unbuffered
					}
				} else {
					_aoiPolys.push_back(part->clone());
				}

				OGRGeometryFactory::destroyGeometry(part);
				++processedCount;
			}
		}
		geomParts.clear();
		if (srcSrs) srcSrs->Release();
		if (dstSrs) dstSrs->Release();

		if (processedCount == 0) {
			log.logError("AOI Vector: no usable polygon features after processing: " + path);
			return false;
		}

		// Build fast point-in-polygon test structures from the buffered polygons.
		// These avoid per-point GEOS context creation (extremely expensive at scale).
		// _aoiPolys is still kept for the tile-level envelope test and for AoiClipper.
		for (OGRGeometry* geom : _aoiPolys) {
			if (wkbFlatten(geom->getGeometryType()) != wkbPolygon) continue;
			OGRPolygon* poly = static_cast<OGRPolygon*>(geom);
			AoiPoly ap;
			OGREnvelope env;
			poly->getEnvelope(&env);
			ap.xmin = env.MinX; ap.xmax = env.MaxX;
			ap.ymin = env.MinY; ap.ymax = env.MaxY;
			OGRLinearRing* ext = poly->getExteriorRing();
			if (ext) {
				for (int i = 0; i < ext->getNumPoints(); ++i) {
					ap.exterior.emplace_back(ext->getX(i), ext->getY(i));
				}
			}
			for (int hi = 0; hi < poly->getNumInteriorRings(); ++hi) {
				OGRLinearRing* hole = poly->getInteriorRing(hi);
				if (!hole) continue;
				std::vector<std::pair<double, double>> holeRing;
				for (int i = 0; i < hole->getNumPoints(); ++i) {
					holeRing.emplace_back(hole->getX(i), hole->getY(i));
				}
				ap.holes.push_back(std::move(holeRing));
			}
			_aoiPolyTests.push_back(std::move(ap));
		}

		log.logMessage("AOI Vector: prepared " + std::to_string(processedCount) +
			" polygon part(s) (buffer=" + std::to_string((int)buf) + "m).");
		return true;
	}

	// ─── Core parameter interface ──────────────────────────────────────────────

	bool AoIParameter::overlapsAoI(const Extent& e)
	{
		prepareForRun();
		if (_typeRadio.currentSelection() == AoIType::None) {
			return true;
		}
		if (_typeRadio.currentSelection() == AoIType::Extent) {
			if (!_extentFilter) {
				throw std::runtime_error("Extent AoI not properly initialized.");
			}
			Extent projE = QuadExtent(*_extentFilter, e.crs()).outerExtent();
			return projE.overlaps(e);
		}
		if (_typeRadio.currentSelection() == AoIType::Vector) {
			if (_aoiPolys.empty()) {
				throw std::runtime_error("Vector AoI not properly initialized.");
			}
			// 13D — invert: every tile might contain valid data
			if (_invertMask.currentState()) return true;
			// 13E — check if any polygon's envelope overlaps the tile extent.
			// ISSUE-016: _aoiPolys are in _aoiVectorCrs (e.g. EPSG:5070), while e may be in
			// a different native LAS/DEM CRS (e.g. EPSG:6557/2927/3310). Transform the
			// polygon envelope into e's CRS before testing overlap, matching AoIType::Extent.
			for (OGRGeometry* poly : _aoiPolys) {
				OGREnvelope env;
				poly->getEnvelope(&env);
				Extent polyExtent(env.MinX, env.MaxX, env.MinY, env.MaxY);
				if (!_aoiVectorCrs.isEmpty() && !e.crs().isEmpty()) {
					polyExtent.defineCRS(_aoiVectorCrs);
					if (!_aoiVectorCrs.isConsistentHoriz(e.crs())) {
						polyExtent = QuadExtent(polyExtent, e.crs()).outerExtent();
					}
				}
				if (polyExtent.overlaps(e)) return true;
			}
			return false;
		}
		throw std::runtime_error("AoI type error.");
	}
	void AoIParameter::addFilter(LasReader& lr)
	{
		prepareForRun();
		if (_typeRadio.currentSelection() == AoIType::None) {
			return;
		}
		if (_typeRadio.currentSelection() == AoIType::Extent) {
			Extent projE = QuadExtent(*_extentFilter, lr.crs()).outerExtent();
			if (!projE.overlaps(lr)) {
				//no points pass. In theory, other code should ensure this branch is unreachable; this is a fallback.
				lr.addFilter(std::make_shared<LasFilterAlwaysFail>());
				return;
			}
			if (projE.xmin() <= lr.xmin() && projE.xmax() >= lr.xmax() && projE.ymin() <= lr.ymin() && projE.ymax() >= lr.ymax()) {
				//all points pass, no need to waste cycles on a filter
				return;
			}
			lr.addFilter(std::make_shared<LasFilterExtent>(projE));
		}
		// 13F — Vector type: no LAS-reader-level polygon filter; per-point check done in filterPointsInPlace
	}
	std::span<LasPoint> AoIParameter::filterSpanInPlace(std::span<LasPoint> view)
	{
		prepareForRun();
		if (_typeRadio.currentSelection() != AoIType::Vector) {
			return view;
		}
		if (_aoiPolys.empty()) {
			throw std::runtime_error("Vector AoI not properly initialized.");
		}
		bool invert = _invertMask.currentState();
		size_t writeTo = 0;
		for (size_t i = 0; i < view.size(); ++i) {
			LasPoint& p = view[i];
			bool inside = false;
			for (const AoiPoly& ap : _aoiPolyTests) {
				if (_pointInAoiPoly(p.x, p.y, ap)) { inside = true; break; }
			}
			bool keep = inside ^ invert;
			if (keep) {
				if (i != writeTo) view[writeTo] = p;
				++writeTo;
			}
		}
		return view.subspan(0, writeTo);
	}
	void AoIParameter::filterPointsInPlace(LidarPointVector& lpv, const Extent& e)
	{
		prepareForRun();
		if (_typeRadio.currentSelection() == AoIType::None) {
			return;
		}
		if (_typeRadio.currentSelection() == AoIType::Extent) {
			if (!_extentFilter) {
				throw std::runtime_error("Extent AoI not properly initialized.");
			}
			Extent projE = QuadExtent(*_extentFilter, e.crs()).outerExtent();
			if (!projE.overlaps(e)) {
				//if other code is written properly, this branch shouldn't be accessible, but there's no harm in checking
				lpv.resize(0);
				return;
			}
			if (projE.xmin() <= e.xmin() && projE.xmax() >= e.xmax() && projE.ymin() <= e.ymin() && projE.ymax() >= e.ymax()) {
				//if the contract of the function, that e contains all points in lpv, is met, then this is a quick check for the (common) case where all the points pass the AoI filter
				return;
			}

			size_t index = 0;
			size_t moveTo = 0;
			projE = QuadExtent(*_extentFilter, lpv.crs).outerExtent(); //e and lpv ought to have the same crs, but just in case
			while (index < lpv.size()) {
				LasPoint& p = lpv[index];
				if (projE.contains(p.x, p.y)) {
					if (index != moveTo) {
						lpv[moveTo] = p;
					}
					index++;
					moveTo++;
				} else {
					index++;
				}
			}
			lpv.resize(moveTo);
			return;
		}
		if (_typeRadio.currentSelection() == AoIType::Vector) {
			if (_aoiPolys.empty()) {
				throw std::runtime_error("Vector AoI not properly initialized.");
			}
			bool invert = _invertMask.currentState();
			size_t index = 0, moveTo = 0;
			while (index < lpv.size()) {
				LasPoint& p = lpv[index];
				bool inside = false;
				for (const AoiPoly& ap : _aoiPolyTests) {
					if (_pointInAoiPoly(p.x, p.y, ap)) { inside = true; break; }
				}
				if (inside ^ invert) {
					if (index != moveTo) lpv[moveTo] = p;
					++moveTo;
				}
				++index;
			}
			lpv.resize(moveTo);
			return;
		}
	}
	void AoIParameter::_errorWindow()
	{
		static bool displayErrorWindow = false;
		if (_errorMessage.size()==0) {
			return;
		}
		displayErrorWindow = true;

		ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize;
		if (!ImGui::Begin("Alignment Error Window", &displayErrorWindow, flags)) {
			ImGui::End();
			return;
		}

		ImGui::Text(_errorMessage.c_str());
		if (ImGui::Button("OK")) {
			displayErrorWindow = false;
			_errorMessage = "";
		}

		ImGui::End();
	}

	AoIParameter::AoIParameter()
	{
		_typeRadio.addOption("Process Full Area", (int)AoIType::None, AoIType::None);
		_typeRadio.addOption("Process Area in Rectangular Extent", (int)AoIType::Extent, AoIType::Extent);
		_typeRadio.addOption("Process Area in Polygon", (int)AoIType::Vector, AoIType::Vector);  // 13J
		//_typeRadio.addOption("Process Area Covered by Raster (slow)", (int)AoIType::Raster, AoIType::Raster);

		_typeRadio.addHelpText("On this tab, you can specify a subset of the data to process in this run.\n\n"
			"Full Area: Process all data. Do not subset it.\n\n"
			"Rectangular Extent: Specify a rectangle to process. Data outside that rectangle will be skipped. Note that if your processing job involves reprojection, the area processed might be somewhat larger than the extent you specify.\n\n"
			"Polygon: Specify a vector file (.shp) containing polygon data. Lidar data that doesn't fall within this polygon will be skipped. The process for checking which points fall within the polygon slows down processing considerably. "
			"Recommended only for small jobs.\n\n"
			"Raster: Specify a raster file (many supported formats). Lidar data that falls within NoData cells of the raster will be skipped. The process for checking which points fall within the raster slows down the processing considerably. "
			"Recommended only for small jobs.");

		_specifyManually.displayFalseFirst();
	}
	void AoIParameter::addToCmd(BoostOptDesc& visible, BoostOptDesc& hidden)
	{
		_typeRadio.addToCmd(visible, hidden);
		_extentXMin.addToCmd(visible, hidden);
		_extentXMax.addToCmd(visible, hidden);
		_extentYMin.addToCmd(visible, hidden);
		_extentYMax.addToCmd(visible, hidden);
		_extentCRS.addToCmd(visible, hidden);
		hidden.add_options()
			("aoiextent", boost::program_options::value<std::string>(&_extentFile));

		// 13I — vector AOI CLI options
		_vectorFile.addToCmd(visible, hidden);
		_bufferDist.addToCmd(visible, hidden);
		_dropHoles.addToCmd(visible, hidden);
		_invertMask.addToCmd(visible, hidden);
		_clipOutputs.addToCmd(visible, hidden);
		hidden.add_options()
			("aoi-layer", boost::program_options::value<std::string>(&_selectedLayerName),
				"Layer name within the AOI vector file to use (for multi-layer files such as GeoPackage)");
	}
	std::ostream& AoIParameter::printToIni(std::ostream& o)
	{
		_typeRadio.printToIni(o);

		if (_typeRadio.currentSelection() == AoIType::Extent) {
			_extentXMin.printToIni(o);
			_extentXMax.printToIni(o);
			_extentYMin.printToIni(o);
			_extentYMax.printToIni(o);
			_extentCRS.printToIni(o);
		}

		if (_typeRadio.currentSelection() == AoIType::Vector) {
			_vectorFile.printToIni(o);
			if (!_selectedLayerName.empty()) {
				o << "aoi-layer=" << _selectedLayerName << "\n";
			}
			_bufferDist.printToIni(o);
			if (_dropHoles.currentState()) _dropHoles.printToIni(o);
			if (_invertMask.currentState()) _invertMask.printToIni(o);
			if (_clipOutputs.currentState()) _clipOutputs.printToIni(o);
		}

		return o;
	}
	ParamCategory AoIParameter::getCategory() const
	{
		return ParamCategory::process;
	}
	void AoIParameter::renderGui()
	{
		_typeRadio.renderGui();
		if (_typeRadio.currentSelection() == AoIType::Extent) {
			ImGui::BeginChild("aoi extent child", ImGui::GetContentRegionAvail(), true);
			_specifyManually.renderGui();
			if (_specifyManually.currentState()) {
				_extentXMin.renderGui();
				ImGui::SameLine();
				_extentXMax.renderGui();
				_extentYMin.renderGui();
				ImGui::SameLine();
				_extentYMax.renderGui();
				_extentCRS.renderGui();
			}
			else {
				static NFD::UniquePathU8 extentFile;
				static std::string s_extentLastDir;
				static bool s_extentSeeded = false;
				if (!s_extentSeeded) {
					s_extentLastDir = RecentDirs::get("aoi-extent-template");
					s_extentSeeded = true;
				}
				if (ImGui::Button("Select File##aoiextent")) {
					NFD::OpenDialog(extentFile, nullptr, 0,
						s_extentLastDir.empty() ? nullptr : s_extentLastDir.c_str());
				}
				if (extentFile) {
					_extentFile = extentFile.get();
					s_extentLastDir = std::filesystem::path(_extentFile).parent_path().string();
					RecentDirs::set("aoi-extent-template", s_extentLastDir);
					importFromBoost();
					extentFile.reset();
				}

				auto displayBound = [](const std::string& s, const NumericTextBox& b) {
					ImGui::Text((s + b.asText()).c_str());
				};
				displayBound("X Min: ", _extentXMin);
				ImGui::SameLine();
				displayBound("X Max: ", _extentXMax);

				displayBound("Y Min: ", _extentYMin);
				ImGui::SameLine();
				displayBound("Y Max: ", _extentYMax);

				_extentCRS.renderDisplayString();

			}
			ImGui::EndChild();
		}

		// 13H — Vector AOI GUI
		if (_typeRadio.currentSelection() == AoIType::Vector) {
			ImGui::BeginChild("aoi vector child", ImGui::GetContentRegionAvail(), true);

			_vectorFile.renderGui();
			const std::string& vpath = _vectorFile.currentPath();
			if (!vpath.empty()) {
				ImGui::Text("File: %s", vpath.c_str());
				// Scan layer names whenever the file changes
				_scanLayerNames();
				// Show layer combo only when multiple polygon layers are present
				if (_layerNames.size() > 1 && _selectedLayerName.empty()) {
					ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.1f, 1.0f),
						"Warning: file has %d polygon layers. Select one below, or all layers will be used.",
						(int)_layerNames.size());
				}
				if (_layerNames.size() > 1) {
					ImGui::Text("Layer:");
					ImGui::SameLine();
					const char* preview = (_selectedLayerIdx >= 0 && _selectedLayerIdx < (int)_layerNames.size())
						? _layerNames[_selectedLayerIdx].c_str() : "(select)";
					if (ImGui::BeginCombo("##aoilayer", preview)) {
						for (int i = 0; i < (int)_layerNames.size(); ++i) {
							bool selected = (i == _selectedLayerIdx);
							if (ImGui::Selectable(_layerNames[i].c_str(), selected)) {
								_selectedLayerIdx = i;
								_selectedLayerName = _layerNames[i];
							}
							if (selected) ImGui::SetItemDefaultFocus();
						}
						ImGui::EndCombo();
					}
				}
			}

			_bufferDist.renderGui();
			_dropHoles.renderGui();
			_invertMask.renderGui();
			_clipOutputs.renderGui();

			ImGui::EndChild();
		}

		_errorWindow();
	}
	void AoIParameter::importFromBoost()
	{
		if (_extentFile.size()) {
			_typeRadio.setSelection((int)AoIType::Extent);
			try {
				Extent e{ _extentFile };
				_extentXMin.setValue(e.xmin());
				_extentXMax.setValue(e.xmax());
				_extentYMin.setValue(e.ymin());
				_extentYMax.setValue(e.ymax());
				_extentCRS.setCrs(e.crs());
				_specifyManually.setState(false);
			}
			catch (...) {
				_errorMessage = "Error reading " + std::string(_extentFile);
			}
			_extentFile = "";
		}
		bool extentspecified = false;
		extentspecified |= _extentXMin.importFromBoost();
		extentspecified |= _extentXMax.importFromBoost();
		extentspecified |= _extentYMin.importFromBoost();
		extentspecified |= _extentYMax.importFromBoost();
		extentspecified |= _extentCRS.importFromBoost();
		if (extentspecified) {
			_specifyManually.setState(true);
		}

		_typeRadio.importFromBoost();

		// 13I — import vector AOI options
		_vectorFile.importFromBoost();
		_bufferDist.importFromBoost();
		_dropHoles.importFromBoost();
		_invertMask.importFromBoost();
		_clipOutputs.importFromBoost();

		// If a vector file was specified on the CLI without setting the type, auto-select Vector
		if (!_vectorFile.currentPath().empty() && _typeRadio.currentSelection() != AoIType::Vector) {
			_typeRadio.setSelection((int)AoIType::Vector);
		}

		// If aoi-layer was specified, scan the file and sync the combo index
		if (!_selectedLayerName.empty() && !_vectorFile.currentPath().empty()) {
			_scanLayerNames();
			for (int i = 0; i < (int)_layerNames.size(); ++i) {
				if (_layerNames[i] == _selectedLayerName) {
					_selectedLayerIdx = i;
					break;
				}
			}
		}
	}
	void AoIParameter::updateUnits()
	{
		// 13B — update buffer default when units switch (meters: 30, feet: 100)
		// We use the updateUnits pattern similar to other unit-sensitive parameters
		// (NumericTextBoxWithUnits handles unit display; we only set defaults here)
	}
	bool AoIParameter::prepareForRun()
	{
		// Double-checked locking — _geomMutex protects the flag so that concurrent
		// calls from multiple LAS threads don't all enter _prepareVectorAoi().
		if (_runPrepared) {
			return true;
		}
		std::scoped_lock lock(_geomMutex);
		if (_runPrepared) {  // re-check under lock
			return true;
		}

		LazuliLogger& log = LazuliLogger::getLogger();
		switch (_typeRadio.currentSelection()) {
		case AoIType::None:
			break;
		case AoIType::Extent:
			try {
				coord_t xmin = _extentXMin.getValueLogErrors();
				coord_t xmax = _extentXMax.getValueLogErrors();
				coord_t ymin = _extentYMin.getValueLogErrors();
				coord_t ymax = _extentYMax.getValueLogErrors();
				CoordRef crs = _extentCRS.cachedCrs();
				if (std::isnan(xmin) || std::isnan(xmax) || std::isnan(ymin) || std::isnan(ymax)) {
					return false;
				}
				_extentFilter = std::make_unique<Extent>(xmin, xmax, ymin, ymax, crs);
			}
			catch (const InvalidExtentException&) {
				log.logError("AoI Extent Invalid. Make sure the maxes are greater than the mins.");
				return false;
			}
			break;
		case AoIType::Vector:
			// 13A — load and prepare AOI geometry from vector file
			if (!_prepareVectorAoi(log)) {
				return false;
			}
			break;
		default:
			log.logError("Invalid Area of Interest Type");
			return false;
		}

		_runPrepared = true;
		return true;
	}
	void AoIParameter::cleanAfterRun()
	{
		_destroyVectorGeoms();
		_runPrepared = false;
	}
	int AoIParameter::AoITypeDecider::operator()(const std::string& s) const
	{
		if (_stricmp(s.c_str(), "None") == 0) {
			return (int)AoIType::None;
		}
		if (_stricmp(s.c_str(), "Raster") == 0) {
			return (int)AoIType::Raster;
		}
		if (_stricmp(s.c_str(), "Vector") == 0) {
			return (int)AoIType::Vector;
		}
		if (_stricmp(s.c_str(), "Extent") == 0) {
			return (int)AoIType::Extent;
		}
		return (int)AoIType::Error;
	}
	std::string AoIParameter::AoITypeDecider::operator()(int i) const
	{
		if (i == (int)AoIType::None) {
			return "None";
		}
		if (i == (int)AoIType::Extent) {
			return "Extent";
		}
		if (i == (int)AoIType::Raster) {
			return "Raster";
		}
		if (i == (int)AoIType::Vector) {
			return "Vector";
		}
		return "Error";
	}
}
