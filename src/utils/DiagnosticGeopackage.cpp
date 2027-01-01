#include "DiagnosticGeopackage.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>
#include <cpl_error.h>

#include <chrono>
#include <iomanip>
#include <sstream>
#include <iostream>
#include <vector>
#include <cmath>
#include <limits>

// ParameterManager interface — we need it for open/write methods
// This include chain is heavy but DiagnosticGeopackage.cpp is compiled infrequently
#include "../parameters/ParameterGetter.hpp"
#include "../parameters/DemParameter.hpp"

// LazuliGis types used in writeProcessingTiles / writeLasFiles
#include <Raster.hpp>
#include <QuadExtent.hpp>

namespace lazuli {

DiagnosticGeopackage& DiagnosticGeopackage::get()
{
	static DiagnosticGeopackage instance;
	return instance;
}

DiagnosticGeopackage::~DiagnosticGeopackage()
{
	close();
}

// ─── open / close ──────────────────────────────────────────────────────────

void DiagnosticGeopackage::open(const std::filesystem::path& gpkgPath, ParameterManager& pm)
{
	std::scoped_lock lock{ _mut };

	CPLPushErrorHandler(CPLQuietErrorHandler);

	GDALAllRegister();

	GDALDriver* driver = GetGDALDriverManager()->GetDriverByName("GPKG");
	if (!driver) {
		CPLPopErrorHandler();
		LazuliLogger::getLogger().logWarning("GDAL GPKG driver not available — diagnostic GeoPackage will not be written.");
		return;
	}

	// Determine the path to write to. If the preferred path exists but is locked
	// (e.g., open in QGIS), fall back to a timestamped filename so we never crash.
	std::filesystem::path actualPath = gpkgPath;

	if (std::filesystem::exists(gpkgPath)) {
		std::error_code ec;
		std::filesystem::remove(gpkgPath, ec);
		if (ec) {
			// File is locked — generate a unique fallback name
			auto now = std::chrono::system_clock::now();
			auto t = std::chrono::system_clock::to_time_t(now);
			tm buf{};
			localtime_s(&buf, &t);
			char stamp[20];
			std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &buf);
			actualPath = gpkgPath.parent_path()
				/ (gpkgPath.stem().string() + "_" + stamp + gpkgPath.extension().string());
			LazuliLogger::getLogger().logWarning(
				"Diagnostic GeoPackage is open in another application (e.g. QGIS). "
				"Writing to: " + actualPath.filename().string());
		}
	}

	_ds = driver->Create(actualPath.string().c_str(), 0, 0, 0, GDT_Unknown, nullptr);
	if (!_ds) {
		CPLPopErrorHandler();
		LazuliLogger::getLogger().logWarning("Could not create diagnostic GeoPackage at: " + actualPath.string());
		return;
	}

	CPLPopErrorHandler();

	LazuliLogger::getLogger().logMessage("Diagnostic GeoPackage: " + actualPath.string());
	LazuliLogger::getLogger().logVerbose("[verbose] DiagnosticGeopackage::open creating layers");

	// Create all layers (empty) so the schema is visible even before processing
	std::string crsWkt = pm.outputCrs().getCompleteWKT();
	LazuliLogger::getLogger().logVerbose("[verbose] DiagnosticGeopackage CRS WKT length=" + std::to_string(crsWkt.size()));

	// Fields for las_files layer: (name, OGR field type constant)
	// OFTString=4, OFTInteger=0, OFTInteger64=12, OFTReal=2
	_configLayer = [&]() -> OGRLayer* {
		return _ds->CreateLayer("project_config", nullptr, wkbNone, nullptr);
	}();
	if (_configLayer) {
		OGRFieldDefn keyField("key", OFTString); keyField.SetWidth(256);
		OGRFieldDefn valField("value", OFTString); valField.SetWidth(4096);
		_configLayer->CreateField(&keyField);
		_configLayer->CreateField(&valField);
	}

	_dtmLayer = _addPolygonLayerWithFields("dtm_files", crsWkt, {
		{"dtm_index",    OFTInteger64},
		{"file_path",    OFTString},
		{"native_crs",   OFTString},
		{"xres",         OFTReal},
		{"yres",         OFTReal},
		{"file_size_mb", OFTReal},
	});

	_lasLayer = _addPolygonLayerWithFields("las_files", crsWkt, {
		{"las_index",             OFTInteger64},
		{"file_name",             OFTString},
		{"native_crs",            OFTString},
		{"status",                OFTString},
		{"point_count",           OFTInteger64},
		{"points_passed",         OFTInteger64},
		{"started_at",            OFTString},
		{"completed_at",          OFTString},
		{"error_message",         OFTString},
		{"file_path",             OFTString},
		// Cat 8A columns
		{"aou_lon_min",           OFTReal},
		{"aou_lon_max",           OFTReal},
		{"aou_lat_min",           OFTReal},
		{"aou_lat_max",           OFTReal},
		{"centroid_lon",          OFTReal},
		{"centroid_lat",          OFTReal},
		{"inside_aou",            OFTInteger},
		{"aou_distance_deg",      OFTReal},
		{"crs_feasibility",       OFTString},
		{"crs_feasibility_notes", OFTString},
		// Cat 8D columns
		{"roundtrip_error_m",     OFTReal},
		{"roundtrip_status",      OFTString},
	});

	_tilesLayer = _addPolygonLayerWithFields("processing_tiles", crsWkt, {
		{"tile_id",                   OFTInteger64},
		{"tile_name",                 OFTString},
		{"row",                       OFTInteger},
		{"col",                       OFTInteger},
		{"has_data",                  OFTInteger},
		{"status",                    OFTString},
		{"started_at",                OFTString},
		{"completed_at",              OFTString},
		{"error_message",             OFTString},
		// Cat 8B columns
		{"centroid_lon",              OFTReal},
		{"centroid_lat",              OFTReal},
		{"neighbor_check_n",          OFTString},
		{"neighbor_check_s",          OFTString},
		{"neighbor_check_e",          OFTString},
		{"neighbor_check_w",          OFTString},
		{"neighbor_distance_ratio_max", OFTReal},
		{"is_spatial_outlier",        OFTInteger},
		{"proj_feasibility",          OFTString},
		{"proj_feasibility_notes",    OFTString},
	});

	_csmTilesLayer = _addPolygonLayerWithFields("csm_tiles", crsWkt, {
		{"tile_id",     OFTInteger64},
		{"output_path", OFTString},
		{"xres",        OFTReal},
		{"yres",        OFTReal},
		{"has_data",    OFTInteger},
		{"algorithm",   OFTString},
		{"post_process",OFTString},
	});

	_intTilesLayer = _addPolygonLayerWithFields("intensity_tiles", crsWkt, {
		{"tile_id",     OFTInteger64},
		{"output_path", OFTString},
		{"xres",        OFTReal},
		{"yres",        OFTReal},
	});

	_taoTilesLayer = _addPolygonLayerWithFields("tao_tiles", crsWkt, {
		{"tile_id",          OFTInteger64},
		{"high_point_path",  OFTString},
		{"seg_raster_path",  OFTString},
		{"seg_polygon_path", OFTString},
		{"height_raster_path",OFTString},
		{"tao_count",        OFTInteger},
		{"id_algorithm",     OFTString},
		{"seg_algorithm",    OFTString},
	});

	_pmLayer = [&]() -> OGRLayer* {
		return _ds->CreateLayer("point_metrics", nullptr, wkbNone, nullptr);
	}();
	if (_pmLayer) {
		OGRFieldDefn dirField("output_dir", OFTString); dirField.SetWidth(512);
		OGRFieldDefn rtField("return_types", OFTString); rtField.SetWidth(64);
		OGRFieldDefn extField("extent_wkt", OFTString); extField.SetWidth(2048);
		_pmLayer->CreateField(&dirField);
		_pmLayer->CreateField(&rtField);
		_pmLayer->CreateField(&extField);
	}

	_topoLayer = [&]() -> OGRLayer* {
		return _ds->CreateLayer("topo_metrics", nullptr, wkbNone, nullptr);
	}();
	if (_topoLayer) {
		OGRFieldDefn dirField("output_dir", OFTString); dirField.SetWidth(512);
		OGRFieldDefn mField("metrics_written", OFTString); mField.SetWidth(512);
		OGRFieldDefn extField("extent_wkt", OFTString); extField.SetWidth(2048);
		_topoLayer->CreateField(&dirField);
		_topoLayer->CreateField(&mField);
		_topoLayer->CreateField(&extField);
	}
}

void DiagnosticGeopackage::close()
{
	std::scoped_lock lock{ _mut };
	if (_ds) {
		GDALClose(_ds);
		_ds = nullptr;
		_configLayer = nullptr;
		_lasLayer = nullptr;
		_dtmLayer = nullptr;
		_tilesLayer = nullptr;
		_csmTilesLayer = nullptr;
		_intTilesLayer = nullptr;
		_taoTilesLayer = nullptr;
		_pmLayer = nullptr;
		_topoLayer = nullptr;
	}
}

void DiagnosticGeopackage::startTransaction()
{
	// Public API — takes the lock. Use this when the caller is NOT already
	// inside a method that holds _mut.
	std::scoped_lock lock{ _mut };
	if (_ds) {
		_ds->StartTransaction(TRUE);
	}
}

void DiagnosticGeopackage::commitTransaction()
{
	std::scoped_lock lock{ _mut };
	if (_ds) {
		_ds->CommitTransaction();
	}
}

DiagnosticGeopackage::TransactionGuard::TransactionGuard(DiagnosticGeopackage& g)
	: _gpkg(g)
{
	// Calls the public start/commit so the guard is safe from outside the
	// class (e.g. CrsValidator). Per-method bulk-write loops that already
	// hold _mut should call _ds->StartTransaction directly instead.
	_gpkg.startTransaction();
	_active = true;
}

DiagnosticGeopackage::TransactionGuard::~TransactionGuard()
{
	if (_active) {
		_gpkg.commitTransaction();
	}
}

// ─── Single-threaded initialisation ────────────────────────────────────────

void DiagnosticGeopackage::writeProjectConfig(ParameterManager& pm)
{
	if (!_isOpen() || !_configLayer) return;
	std::scoped_lock lock{ _mut };

	auto parseAndWrite = [&](ParamCategory cat) {
		std::ostringstream ss;
		pm.writeOptions(ss, cat);
		std::istringstream lines(ss.str());
		std::string line;
		while (std::getline(lines, line)) {
			if (line.empty() || line[0] == '#' || line[0] == '[' || line[0] == ';') continue;
			auto pos = line.find('=');
			if (pos == std::string::npos) continue;
			std::string key = line.substr(0, pos);
			std::string val = line.substr(pos + 1);
			_addConfigRow(key, val);
		}
	};

	parseAndWrite(ParamCategory::data);
	parseAndWrite(ParamCategory::process);
	parseAndWrite(ParamCategory::computer);

	// Also write output CRS info as explicit rows
	_addConfigRow("output_crs_name", pm.outputCrs().getShortName());
	_addConfigRow("output_crs_wkt",  pm.outputCrs().getCompleteWKT());
	_addConfigRow("output_folder",   pm.outFolder().string());
	_addConfigRow("run_name",        pm.name());
}

void DiagnosticGeopackage::writeLasFiles(ParameterManager& pm)
{
	if (!_isOpen() || !_lasLayer) return;
	std::scoped_lock lock{ _mut };

	const auto& extents = pm.lasExtents();
	std::string crsName = pm.outputCrs().getShortName();

	// Single SQLite transaction around all SetFeature calls. Without this,
	// each row commits separately and over SMB that's a network roundtrip
	// per LAS file — 8857 LAS = hours; one transaction = seconds.
	_ds->StartTransaction(TRUE);
	for (size_t i = 0; i < extents.size(); ++i) {
		const auto& e = extents[i];
		int64_t fid = _writePolygonFeature(_lasLayer, e.xmin(), e.xmax(), e.ymin(), e.ymax());
		OGRFeature* feat = fid < 0 ? nullptr : _lasLayer->GetFeature(fid);
		if (!feat) continue;
		feat->SetField("las_index",    static_cast<GIntBig>(i));
		feat->SetField("file_name",    "");  // filled in during lasThread
		feat->SetField("native_crs",   e.crs().isEmpty() ? crsName.c_str() : e.crs().getShortName().c_str());
		feat->SetField("status",       "pending");
		feat->SetField("point_count",  GIntBig(-1));
		feat->SetField("points_passed",GIntBig(-1));
		feat->SetField("started_at",   "");
		feat->SetField("completed_at", "");
		feat->SetField("error_message","");
		_lasLayer->SetFeature(feat);
		_lasFids[i] = feat->GetFID();
		OGRFeature::DestroyFeature(feat);
	}
	_ds->CommitTransaction();
}

void DiagnosticGeopackage::writeDtmFiles(ParameterManager& pm)
{
	if (!_isOpen() || !_dtmLayer) return;
	std::scoped_lock lock{ _mut };

	const CoordRef& outCrs = pm.outputCrs();
	const auto& dfas = pm.getParam<DemParameter>().demFileAligns();

	_ds->StartTransaction(TRUE);
	for (size_t i = 0; i < dfas.size(); ++i) {
		const auto& dfa = dfas[i];

		Extent projExt;
		try {
			projExt = QuadExtent(dfa.align, outCrs).outerExtent();
		}
		catch (...) {
			continue;
		}

		int64_t fid = _writePolygonFeature(_dtmLayer, projExt.xmin(), projExt.xmax(), projExt.ymin(), projExt.ymax());
		OGRFeature* feat = fid < 0 ? nullptr : _dtmLayer->GetFeature(fid);
		if (!feat) continue;

		std::string crsName = dfa.align.crs().isEmpty() ? "" : dfa.align.crs().getShortName();

		double fileSizeMb = 0.0;
		std::error_code ec;
		auto fsz = std::filesystem::file_size(dfa.file, ec);
		if (!ec) fileSizeMb = static_cast<double>(fsz) / (1024.0 * 1024.0);

		feat->SetField("dtm_index",    static_cast<GIntBig>(i));
		feat->SetField("file_path",    dfa.file.string().c_str());
		feat->SetField("native_crs",   crsName.c_str());
		feat->SetField("xres",         std::abs(dfa.align.xres()));
		feat->SetField("yres",         std::abs(dfa.align.yres()));
		feat->SetField("file_size_mb", fileSizeMb);
		_dtmLayer->SetFeature(feat);
		OGRFeature::DestroyFeature(feat);
	}
	_ds->CommitTransaction();
}

void DiagnosticGeopackage::writeProcessingTiles(ParameterManager& pm)
{
	if (!_isOpen() || !_tilesLayer) return;
	std::scoped_lock lock{ _mut };

	auto layout = pm.layout();
	if (!layout) return;

	coord_t xAdj = layout->xres() / 2.0;
	coord_t yAdj = layout->yres() / 2.0;

	_ds->StartTransaction(TRUE);
	for (cell_t cell : CellIterator(*layout)) {
		bool hasData = layout->atCellUnsafe(cell).has_value();
		coord_t xc = layout->xFromCell(cell);
		coord_t yc = layout->yFromCell(cell);
		double xmin = xc - xAdj, xmax = xc + xAdj;
		double ymin = yc - yAdj, ymax = yc + yAdj;

		int64_t fid = _writePolygonFeature(_tilesLayer, xmin, xmax, ymin, ymax);
		OGRFeature* feat = fid < 0 ? nullptr : _tilesLayer->GetFeature(fid);
		if (!feat) continue;

		std::string name = pm.layoutTileName(cell);
		int row = static_cast<int>(layout->rowFromCell(cell)) + 1;
		int col = static_cast<int>(layout->colFromCell(cell)) + 1;

		feat->SetField("tile_id",      static_cast<GIntBig>(cell));
		feat->SetField("tile_name",    name.c_str());
		feat->SetField("row",          row);
		feat->SetField("col",          col);
		feat->SetField("has_data",     hasData ? 1 : 0);
		feat->SetField("status",       hasData ? "pending" : "no_data");
		feat->SetField("started_at",   "");
		feat->SetField("completed_at", "");
		feat->SetField("error_message","");
		_tilesLayer->SetFeature(feat);
		_tileFids[static_cast<size_t>(cell)] = feat->GetFID();
		OGRFeature::DestroyFeature(feat);

		// Cache extent for product-layer geometry
		_tileExtents[static_cast<size_t>(cell)] = { xmin, xmax, ymin, ymax };
	}
	_ds->CommitTransaction();
}

// ─── Thread-safe status updates ─────────────────────────────────────────────

void DiagnosticGeopackage::updateLasStatus(size_t index, const std::string& status,
	const std::string& filePath, int64_t pointCount,
	int64_t pointsPassed, const std::string& errorMsg)
{
	if (!_isOpen() || !_lasLayer) return;
	std::scoped_lock lock{ _mut };

	std::string ts = _nowTimestamp();
	auto it = _lasFids.find(index);
	if (it == _lasFids.end()) return;

	OGRFeature* feat = _lasLayer->GetFeature(static_cast<GIntBig>(it->second));
	if (!feat) return;

	if (!filePath.empty()) {
		std::string fname = std::filesystem::path(filePath).filename().string();
		feat->SetField("file_name", fname.c_str());
		feat->SetField("file_path", filePath.c_str());
	}
	feat->SetField("status", status.c_str());
	if (pointCount >= 0) feat->SetField("point_count",   static_cast<GIntBig>(pointCount));
	if (pointsPassed >= 0) feat->SetField("points_passed", static_cast<GIntBig>(pointsPassed));
	if (status == "processing") feat->SetField("started_at",   ts.c_str());
	else                        feat->SetField("completed_at", ts.c_str());
	if (!errorMsg.empty()) feat->SetField("error_message", errorMsg.c_str());
	_lasLayer->SetFeature(feat);
	OGRFeature::DestroyFeature(feat);
}

void DiagnosticGeopackage::setTileProcessing(size_t tile)
{
	_updateTileStatus(tile, "processing", _nowTimestamp(), "");
}
void DiagnosticGeopackage::setTileComplete(size_t tile)
{
	_updateTileStatus(tile, "complete", _nowTimestamp(), "");
}
void DiagnosticGeopackage::setTileNoData(size_t tile)
{
	_updateTileStatus(tile, "no_data", _nowTimestamp(), "");
}
void DiagnosticGeopackage::setTileError(size_t tile, const std::string& errorMsg)
{
	_updateTileStatus(tile, "error", _nowTimestamp(), errorMsg);
}

// ─── Product tile additions ──────────────────────────────────────────────────

void DiagnosticGeopackage::addCsmTile(size_t tile,
	const std::filesystem::path& outputPath,
	double xres, double yres, bool hasData,
	const std::string& algorithm, const std::string& postProcess)
{
	if (!_isOpen() || !_csmTilesLayer) return;
	std::scoped_lock lock{ _mut };

	auto it = _tileExtents.find(tile);
	if (it == _tileExtents.end()) return;
	const auto& ext = it->second;

	int64_t fid = _writePolygonFeature(_csmTilesLayer, ext.xmin, ext.xmax, ext.ymin, ext.ymax);
	OGRFeature* feat = fid < 0 ? nullptr : _csmTilesLayer->GetFeature(fid);
	if (!feat) return;
	feat->SetField("tile_id",     static_cast<GIntBig>(tile));
	feat->SetField("output_path", outputPath.string().c_str());
	feat->SetField("xres",        xres);
	feat->SetField("yres",        yres);
	feat->SetField("has_data",    hasData ? 1 : 0);
	feat->SetField("algorithm",   algorithm.c_str());
	feat->SetField("post_process",postProcess.c_str());
	_csmTilesLayer->SetFeature(feat);
	OGRFeature::DestroyFeature(feat);
}

void DiagnosticGeopackage::addIntensityTile(size_t tile,
	const std::filesystem::path& outputPath,
	double xres, double yres)
{
	if (!_isOpen() || !_intTilesLayer) return;
	std::scoped_lock lock{ _mut };

	auto it = _tileExtents.find(tile);
	if (it == _tileExtents.end()) return;
	const auto& ext = it->second;

	int64_t fid = _writePolygonFeature(_intTilesLayer, ext.xmin, ext.xmax, ext.ymin, ext.ymax);
	OGRFeature* feat = fid < 0 ? nullptr : _intTilesLayer->GetFeature(fid);
	if (!feat) return;
	feat->SetField("tile_id",     static_cast<GIntBig>(tile));
	feat->SetField("output_path", outputPath.string().c_str());
	feat->SetField("xres",        xres);
	feat->SetField("yres",        yres);
	_intTilesLayer->SetFeature(feat);
	OGRFeature::DestroyFeature(feat);
}

void DiagnosticGeopackage::addTaoTile(size_t tile,
	const std::filesystem::path& highPointPath,
	const std::filesystem::path& segRasterPath,
	const std::filesystem::path& segPolygonPath,
	const std::filesystem::path& heightPath,
	int taoCount,
	const std::string& idAlgorithm,
	const std::string& segAlgorithm)
{
	if (!_isOpen() || !_taoTilesLayer) return;
	std::scoped_lock lock{ _mut };

	auto it = _tileExtents.find(tile);
	if (it == _tileExtents.end()) return;
	const auto& ext = it->second;

	int64_t fid = _writePolygonFeature(_taoTilesLayer, ext.xmin, ext.xmax, ext.ymin, ext.ymax);
	OGRFeature* feat = fid < 0 ? nullptr : _taoTilesLayer->GetFeature(fid);
	if (!feat) return;
	feat->SetField("tile_id",           static_cast<GIntBig>(tile));
	feat->SetField("high_point_path",   highPointPath.string().c_str());
	feat->SetField("seg_raster_path",   segRasterPath.string().c_str());
	feat->SetField("seg_polygon_path",  segPolygonPath.string().c_str());
	feat->SetField("height_raster_path",heightPath.string().c_str());
	feat->SetField("tao_count",         taoCount);
	feat->SetField("id_algorithm",      idAlgorithm.c_str());
	feat->SetField("seg_algorithm",     segAlgorithm.c_str());
	_taoTilesLayer->SetFeature(feat);
	OGRFeature::DestroyFeature(feat);
}

void DiagnosticGeopackage::addPointMetricsEntry(const std::filesystem::path& outputDir,
	const std::string& returnTypes)
{
	if (!_isOpen() || !_pmLayer) return;
	std::scoped_lock lock{ _mut };

	OGRFeature* feat = OGRFeature::CreateFeature(_pmLayer->GetLayerDefn());
	if (!feat) return;
	feat->SetField("output_dir",   outputDir.string().c_str());
	feat->SetField("return_types", returnTypes.c_str());
	feat->SetField("extent_wkt",   _tileExtentsUnionWkt().c_str());
	_pmLayer->CreateFeature(feat);
	OGRFeature::DestroyFeature(feat);
}

void DiagnosticGeopackage::addTopoMetricsEntry(const std::filesystem::path& outputDir,
	const std::string& metricsWritten)
{
	if (!_isOpen() || !_topoLayer) return;
	std::scoped_lock lock{ _mut };

	OGRFeature* feat = OGRFeature::CreateFeature(_topoLayer->GetLayerDefn());
	if (!feat) return;
	feat->SetField("output_dir",      outputDir.string().c_str());
	feat->SetField("metrics_written", metricsWritten.c_str());
	feat->SetField("extent_wkt",      _tileExtentsUnionWkt().c_str());
	_topoLayer->CreateFeature(feat);
	OGRFeature::DestroyFeature(feat);
}

std::string DiagnosticGeopackage::_tileExtentsUnionWkt() const
{
	if (_tileExtents.empty()) return "";

	double xmin = std::numeric_limits<double>::max();
	double xmax = std::numeric_limits<double>::lowest();
	double ymin = std::numeric_limits<double>::max();
	double ymax = std::numeric_limits<double>::lowest();
	for (const auto& kv : _tileExtents) {
		const TileExtent& e = kv.second;
		if (e.xmin < xmin) xmin = e.xmin;
		if (e.xmax > xmax) xmax = e.xmax;
		if (e.ymin < ymin) ymin = e.ymin;
		if (e.ymax > ymax) ymax = e.ymax;
	}

	std::ostringstream oss;
	oss.setf(std::ios::fixed);
	oss << std::setprecision(6) << "POLYGON(("
		<< xmin << " " << ymin << ","
		<< xmax << " " << ymin << ","
		<< xmax << " " << ymax << ","
		<< xmin << " " << ymax << ","
		<< xmin << " " << ymin << "))";
	return oss.str();
}

// ─── Cat 8 CRS validation writes ─────────────────────────────────────────────

void DiagnosticGeopackage::addOutputCrsConfigRow(const std::string& key, const std::string& value)
{
	if (!_isOpen() || !_configLayer) return;
	std::scoped_lock lock{ _mut };
	_addConfigRow(key, value);
}

void DiagnosticGeopackage::updateLasCrsValidation(size_t index,
	double aouLonMin, double aouLonMax,
	double aouLatMin, double aouLatMax,
	double centroidLon, double centroidLat,
	int    insideAou,
	double aouDistanceDeg,
	const std::string& crsFeasibility,
	const std::string& crsFeasibilityNotes,
	double roundtripErrorM,
	const std::string& roundtripStatus)
{
	if (!_isOpen() || !_lasLayer) return;
	std::scoped_lock lock{ _mut };

	auto it = _lasFids.find(index);
	if (it == _lasFids.end()) return;

	OGRFeature* feat = _lasLayer->GetFeature(static_cast<GIntBig>(it->second));
	if (!feat) return;

	auto setReal = [&](const char* field, double v) {
		if (!std::isnan(v)) feat->SetField(field, v);
	};

	setReal("aou_lon_min",       aouLonMin);
	setReal("aou_lon_max",       aouLonMax);
	setReal("aou_lat_min",       aouLatMin);
	setReal("aou_lat_max",       aouLatMax);
	setReal("centroid_lon",      centroidLon);
	setReal("centroid_lat",      centroidLat);
	feat->SetField("inside_aou",            insideAou);
	setReal("aou_distance_deg",  aouDistanceDeg);
	feat->SetField("crs_feasibility",       crsFeasibility.c_str());
	feat->SetField("crs_feasibility_notes", crsFeasibilityNotes.c_str());
	setReal("roundtrip_error_m", roundtripErrorM);
	feat->SetField("roundtrip_status",      roundtripStatus.c_str());

	_lasLayer->SetFeature(feat);
	OGRFeature::DestroyFeature(feat);
}

void DiagnosticGeopackage::updateTileProjValidation(size_t tile,
	double centroidLon, double centroidLat,
	const std::string& neighborN,
	const std::string& neighborS,
	const std::string& neighborE,
	const std::string& neighborW,
	double neighborDistRatioMax,
	int    isSpatialOutlier,
	const std::string& projFeasibility,
	const std::string& projFeasibilityNotes)
{
	if (!_isOpen() || !_tilesLayer) return;
	std::scoped_lock lock{ _mut };

	auto it = _tileFids.find(tile);
	if (it == _tileFids.end()) return;

	OGRFeature* feat = _tilesLayer->GetFeature(static_cast<GIntBig>(it->second));
	if (!feat) return;

	auto setReal = [&](const char* field, double v) {
		if (!std::isnan(v)) feat->SetField(field, v);
	};

	setReal("centroid_lon",               centroidLon);
	setReal("centroid_lat",               centroidLat);
	feat->SetField("neighbor_check_n",              neighborN.c_str());
	feat->SetField("neighbor_check_s",              neighborS.c_str());
	feat->SetField("neighbor_check_e",              neighborE.c_str());
	feat->SetField("neighbor_check_w",              neighborW.c_str());
	setReal("neighbor_distance_ratio_max", neighborDistRatioMax);
	feat->SetField("is_spatial_outlier",            isSpatialOutlier);
	feat->SetField("proj_feasibility",              projFeasibility.c_str());
	feat->SetField("proj_feasibility_notes",        projFeasibilityNotes.c_str());

	_tilesLayer->SetFeature(feat);
	OGRFeature::DestroyFeature(feat);
}

// ─── Private helpers ─────────────────────────────────────────────────────────

std::string DiagnosticGeopackage::_nowTimestamp() const
{
	using namespace std::chrono;
	auto now = system_clock::now();
	auto t = system_clock::to_time_t(now);
	std::tm buf{};
#ifdef _WIN32
	localtime_s(&buf, &t);
#else
	localtime_r(&t, &buf);
#endif
	std::ostringstream ss;
	ss << std::put_time(&buf, "%Y-%m-%dT%H:%M:%S");
	return ss.str();
}

void DiagnosticGeopackage::_addConfigRow(const std::string& key, const std::string& value)
{
	if (!_configLayer) return;
	OGRFeature* feat = OGRFeature::CreateFeature(_configLayer->GetLayerDefn());
	if (!feat) return;
	feat->SetField("key",   key.c_str());
	feat->SetField("value", value.c_str());
	_configLayer->CreateFeature(feat);
	OGRFeature::DestroyFeature(feat);
}

void DiagnosticGeopackage::_updateTileStatus(size_t tile, const std::string& status,
	const std::string& timestamp, const std::string& errorMsg)
{
	if (!_isOpen() || !_tilesLayer) return;
	std::scoped_lock lock{ _mut };

	auto it = _tileFids.find(tile);
	if (it == _tileFids.end()) return;

	OGRFeature* feat = _tilesLayer->GetFeature(static_cast<GIntBig>(it->second));
	if (!feat) return;
	feat->SetField("status", status.c_str());
	if (status == "processing") feat->SetField("started_at",   timestamp.c_str());
	else                        feat->SetField("completed_at", timestamp.c_str());
	if (!errorMsg.empty())      feat->SetField("error_message", errorMsg.c_str());
	_tilesLayer->SetFeature(feat);
	OGRFeature::DestroyFeature(feat);
}

OGRLayer* DiagnosticGeopackage::_addPolygonLayerWithFields(
	const char* name, const std::string& crsWkt,
	const std::vector<std::pair<std::string, int>>& fields)
{
	OGRSpatialReference* srs = nullptr;
	OGRSpatialReference localSrs;
	if (!crsWkt.empty()) {
		const char* wktPtr = crsWkt.c_str();
		if (localSrs.importFromWkt(&wktPtr) == OGRERR_NONE) {
			localSrs.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
			srs = &localSrs;
		}
	}

	OGRLayer* layer = _ds->CreateLayer(name, srs, wkbPolygon, nullptr);
	if (!layer) return nullptr;

	for (const auto& [fieldName, fieldType] : fields) {
		OGRFieldDefn fd(fieldName.c_str(), static_cast<OGRFieldType>(fieldType));
		if (fieldType == OFTString) fd.SetWidth(512);
		layer->CreateField(&fd);
	}
	return layer;
}

int64_t DiagnosticGeopackage::_writePolygonFeature(OGRLayer* layer,
	double xmin, double xmax, double ymin, double ymax)
{
	OGRLinearRing ring;
	ring.addPoint(xmin, ymin);
	ring.addPoint(xmin, ymax);
	ring.addPoint(xmax, ymax);
	ring.addPoint(xmax, ymin);
	ring.addPoint(xmin, ymin);
	OGRPolygon poly;
	poly.addRing(&ring);

	OGRFeature* feat = OGRFeature::CreateFeature(layer->GetLayerDefn());
	if (!feat) return -1;
	feat->SetGeometry(&poly);
	layer->CreateFeature(feat);
	int64_t fid = feat->GetFID();
	OGRFeature::DestroyFeature(feat);
	return fid;
}

} // namespace lazuli
