#pragma once
#ifndef LP_DIAGNOSTICGEOPACKAGE_H
#define LP_DIAGNOSTICGEOPACKAGE_H

#include <filesystem>
#include <string>
#include <mutex>
#include <unordered_map>
#include <cstddef>
#include <cstdint>

// Forward declarations — full types only needed in .cpp
class GDALDataset;
class OGRLayer;

namespace lazuli {

class ParameterManager;

class DiagnosticGeopackage {
public:
	static DiagnosticGeopackage& get();

	// Called once at the start of processFullArea()
	void open(const std::filesystem::path& gpkgPath, ParameterManager& pm);
	void close();

	// Wrap bulk inserts/updates in a single SQLite transaction. Without this,
	// each SetFeature is its own commit + fsync — over SMB that's a network
	// roundtrip per row, which turns 8857 LAS updates into hours instead of
	// seconds. RAII helper TransactionGuard below.
	void startTransaction();
	void commitTransaction();

	// RAII transaction guard. Constructed at top of a bulk loop; commits on
	// scope exit. Aborts (no rollback) if an exception is in flight — the
	// behaviour matches a "commit what we have so far" intent.
	class TransactionGuard {
	public:
		explicit TransactionGuard(DiagnosticGeopackage& g);
		~TransactionGuard();
		TransactionGuard(const TransactionGuard&) = delete;
		TransactionGuard& operator=(const TransactionGuard&) = delete;
	private:
		DiagnosticGeopackage& _gpkg;
		bool _active = false;
	};

	// Called once during prepareForRun() phase (single-threaded)
	void writeProjectConfig(ParameterManager& pm);
	void writeLasFiles(ParameterManager& pm);
	void writeDtmFiles(ParameterManager& pm);
	void writeProcessingTiles(ParameterManager& pm);

	// Called from lasThread() — thread-safe
	void updateLasStatus(size_t index, const std::string& status,
		const std::string& filePath = "",
		int64_t pointCount = -1,
		int64_t pointsPassed = -1,
		const std::string& errorMsg = "");

	// Called from tileThread() — thread-safe
	void setTileProcessing(size_t tile);
	void setTileComplete(size_t tile);
	void setTileNoData(size_t tile);
	void setTileError(size_t tile, const std::string& errorMsg = "");

	// Called from handler cleanup / handleCsmTile — thread-safe
	void addCsmTile(size_t tile,
		const std::filesystem::path& outputPath,
		double xres, double yres, bool hasData,
		const std::string& algorithm,
		const std::string& postProcess);

	void addIntensityTile(size_t tile,
		const std::filesystem::path& outputPath,
		double xres, double yres);

	void addTaoTile(size_t tile,
		const std::filesystem::path& highPointPath,
		const std::filesystem::path& segRasterPath,
		const std::filesystem::path& segPolygonPath,
		const std::filesystem::path& heightPath,
		int taoCount,
		const std::string& idAlgorithm,
		const std::string& segAlgorithm);

	void addPointMetricsEntry(const std::filesystem::path& outputDir,
		const std::string& returnTypes);

	void addTopoMetricsEntry(const std::filesystem::path& outputDir,
		const std::string& metricsWritten);

	// Called from CrsValidator — single-threaded during prepareForRun()

	// Write a key/value row to project_config (8E / 8C / 8G results)
	void addOutputCrsConfigRow(const std::string& key, const std::string& value);

	// 8A + 8D — per-LAS CRS validation columns
	void updateLasCrsValidation(size_t index,
		double aouLonMin, double aouLonMax,
		double aouLatMin, double aouLatMax,
		double centroidLon, double centroidLat,
		int    insideAou,
		double aouDistanceDeg,
		const std::string& crsFeasibility,
		const std::string& crsFeasibilityNotes,
		double roundtripErrorM,
		const std::string& roundtripStatus);

	// 8B — per-tile projection validation columns
	void updateTileProjValidation(size_t tile,
		double centroidLon, double centroidLat,
		const std::string& neighborN,
		const std::string& neighborS,
		const std::string& neighborE,
		const std::string& neighborW,
		double neighborDistRatioMax,
		int    isSpatialOutlier,
		const std::string& projFeasibility,
		const std::string& projFeasibilityNotes);

private:
	DiagnosticGeopackage() = default;
	~DiagnosticGeopackage();
	DiagnosticGeopackage(const DiagnosticGeopackage&) = delete;
	DiagnosticGeopackage& operator=(const DiagnosticGeopackage&) = delete;

	mutable std::mutex _mut;
	GDALDataset* _ds = nullptr;

	OGRLayer* _configLayer = nullptr;
	OGRLayer* _lasLayer = nullptr;
	OGRLayer* _dtmLayer = nullptr;
	OGRLayer* _tilesLayer = nullptr;
	OGRLayer* _csmTilesLayer = nullptr;
	OGRLayer* _intTilesLayer = nullptr;
	OGRLayer* _taoTilesLayer = nullptr;
	OGRLayer* _pmLayer = nullptr;
	OGRLayer* _topoLayer = nullptr;

	// FID maps — written single-threaded, read-only during parallel phase
	std::unordered_map<size_t, int64_t> _lasFids;   // las_index  → GPKG FID
	std::unordered_map<size_t, int64_t> _tileFids;  // tile cell  → GPKG FID

	// Tile extents cached for product-layer geometry — written single-threaded
	struct TileExtent { double xmin, xmax, ymin, ymax; };
	std::unordered_map<size_t, TileExtent> _tileExtents;

	bool _isOpen() const noexcept { return _ds != nullptr; }
	std::string _nowTimestamp() const;

	// Internal helpers — all called under _mut
	void _addConfigRow(const std::string& key, const std::string& value);
	void _updateTileStatus(size_t tile, const std::string& status,
		const std::string& timestamp, const std::string& errorMsg);
	void _updateLasRow(size_t index, const std::string& status,
		const std::string& filePath, int64_t pointCount,
		int64_t pointsPassed, const std::string& timestamp,
		const std::string& errorMsg);
	OGRLayer* _addPolygonLayerWithFields(const char* name, const std::string& crsWkt,
		const std::vector<std::pair<std::string, int>>& fields);
	int64_t _writePolygonFeature(OGRLayer* layer,
		double xmin, double xmax, double ymin, double ymax);
	std::string _tileExtentsUnionWkt() const;
};

} // namespace lazuli
#endif
