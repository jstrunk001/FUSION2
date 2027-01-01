#pragma once
#ifndef LP_AOIPARAMETER_H
#define LP_AOIPARAMETER_H

#include"Parameter.hpp"

// Forward-declare OGR types to avoid pulling GDAL headers into every translation unit
class OGRGeometry;
class OGRSpatialReference;

namespace lazuli {

	class AoIParameter : public Parameter {
	public:
		AoIParameter();
		LAZULI_PARAMETER_REGISTER_DECLARE;

		void addToCmd(BoostOptDesc& visible,
			BoostOptDesc& hidden) override;

		std::ostream& printToIni(std::ostream& o) override;

		ParamCategory getCategory() const override;

		void renderGui() override;

		void importFromBoost() override;
		void updateUnits() override;

		bool prepareForRun() override;
		void cleanAfterRun() override;

		void reset() override;

		//this function indicates whether an area (presumably representing a las file) should be entirely skipped
		bool overlapsAoI(const Extent& e);

		//this function adds a filter to the LasReader, if appropriate. It will perform the transformations necessary to ensure projections are handled properly.
		void addFilter(LasReader& lr);

		//this function modified lpv to only contain points that fall within the AoI. e is an extent which much contain all points in lpv; presumably the extent of the las file that the points came from
		void filterPointsInPlace(LidarPointVector& lpv, const Extent& e);

		// Filters a contiguous span of LasPoint in-place (compacts, returns reduced span).
		// Only performs work for Vector AOI type; for other types returns the span unchanged.
		std::span<LasPoint> filterSpanInPlace(std::span<LasPoint> view);

		// Returns the pre-buffer polygon list for use by AoiClipper (13G).
		const std::vector<OGRGeometry*>& aoiPolysNoBuf() const;

		// Returns true if the clip option is enabled (13G).
		bool doClip() const;

	private:

		bool _runPrepared = false;

		void _errorWindow();

		std::string _errorMessage = "";

		enum class AoIType {
			None = 0,
			Extent = 1,
			Raster = 2,
			Vector = 3,
			Error = -1
		};

		class AoITypeDecider {
		public:
			int operator()(const std::string& s) const;
			std::string operator()(int i) const;
		};
		RadioSelect<AoITypeDecider, AoIType> _typeRadio{ "Area of Interest:","aoi" };

		RadioBoolean _specifyManually{ "","Specify Manually","Specify From File" };
		NumericTextBox _extentXMin{ "Min X","aoixmin",0 };
		NumericTextBox _extentXMax{ "Max X","aoixmax",0 };
		NumericTextBox _extentYMin{ "Min Y","aoiymin",0 };
		NumericTextBox _extentYMax{ "Max Y","aoiymax",0 };
		CRSInput _extentCRS{ "CRS","aoicrs","Same as Output" };
		std::string _extentFile = "";
		std::unique_ptr<Extent> _extentFilter;

		// ── Vector AOI state (13A–13F) ─────────────────────────────────────────
		FileSelectButton _vectorFile{ "AOI Vector File","aoi-vector","Path to a polygon vector file (shapefile, GPKG, GDB, etc.) to use as the area of interest" };
		NumericTextBoxWithUnits _bufferDist{ "Buffer distance","aoi-buffer",30,
			"Buffer the AOI polygon by this distance (in output units) before use. Default: 30 m / 100 ft" };
		CheckBox _dropHoles{ "Drop interior holes","aoi-drop-holes","Remove interior rings (holes) from the AOI polygon" };
		CheckBox _invertMask{ "Invert mask (process area outside polygon)","aoi-invert","Process the area outside the polygon instead of inside" };
		CheckBox _clipOutputs{ "Clip output rasters to polygon boundary","aoi-clip","After processing, clip all raster outputs to the hard AOI polygon boundary" };

		// Layer selection for multi-layer formats (e.g. GeoPackage)
		std::vector<std::string> _layerNames;   // polygon-bearing layer names found in current file
		int _selectedLayerIdx = 0;              // index into _layerNames
		std::string _selectedLayerName;         // persisted layer name (written to ini, read from CLI)
		std::string _lastScannedPath;           // file path used to populate _layerNames (to avoid re-scan)
		void _scanLayerNames();                 // populate _layerNames from _vectorFile.currentPath()

		// Mutex used only for double-checked locking in prepareForRun().
		// Worker threads do NOT hold this mutex during point tests.
		mutable std::mutex _geomMutex;

		// Prepared OGR geometries (owned; destroyed in cleanAfterRun).
		// Stored as individual polygons rather than a MultiPolygon to avoid
		// GEOS crashes when assembling overlapping or adjacent sub-polygons.
		std::vector<OGRGeometry*> _aoiPolys;      // buffered (for point/tile tests via OGR)
		std::vector<OGRGeometry*> _aoiPolysNoBuf; // pre-buffer (for output clip)
		CoordRef _aoiVectorCrs;                   // CRS of _aoiPolys (for cross-CRS overlapsAoI)

		// Fast, no-GEOS point-in-polygon test structures.
		// Built from _aoiPolys during prepareForRun(); read-only afterwards.
		// Avoids per-point GEOS context creation (which is prohibitively slow at scale).
		struct AoiPoly {
			double xmin, xmax, ymin, ymax;                              // bbox for fast rejection
			std::vector<std::pair<double, double>> exterior;            // exterior ring vertices
			std::vector<std::vector<std::pair<double, double>>> holes;  // interior ring vertices
		};
		std::vector<AoiPoly> _aoiPolyTests;

		// Ray-casting point-in-ring test (standard algorithm, no GEOS).
		static bool _pointInRing(double x, double y,
			const std::vector<std::pair<double, double>>& ring);

		// Full point-in-polygon test: exterior ring check + hole exclusion.
		static bool _pointInAoiPoly(double x, double y, const AoiPoly& poly);

		// Helpers
		void _destroyVectorGeoms();
		bool _prepareVectorAoi(LazuliLogger& log);
	};
}

#endif
