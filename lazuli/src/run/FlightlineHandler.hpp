#pragma once
#ifndef LP_FLIGHTLINEHANDLER_H
#define LP_FLIGHTLINEHANDLER_H

#include"ProductHandler.hpp"

namespace lazuli {

	// Cat 34: Flightline Vector Layer handler.
	//
	// Emits flightlines.gpkg under <out>/Flightlines/ with two layers:
	//   - centerlines: MultiLineString, one feature per pointSourceID
	//                  (moving-median XY smoothing over a 0.5 s window of first
	//                  returns, decimated to roughly every 100 m of along-track
	//                  distance).
	//   - extents:    Polygon, one feature per pointSourceID (convex hull of
	//                  retained XY via Andrew's monotone chain).
	//
	// Per-feature attributes on both layers:
	//   source_id, n_points, gps_time_start, gps_time_end,
	//   centerline_length_m, hull_area_m2.
	//
	// Thread-safety: per-source-ID accumulators are stored as unique_ptr in a
	// single map; a global mutex guards map insertions and the (rare) thinned-
	// sample appends. We thin to every Nth first return, so contention is low.
	class FlightlineHandler : public ProductHandler {
	public:
		using ParamGetter = FlightlineParameterGetter;
		FlightlineHandler(ParamGetter* p);
		HANDLER_REGISTER_DECLARATION;

		void prepareForRun() override;
		void handlePoints(const std::span<LasPoint>& points, const Extent& e, size_t index) override;
		void finishLasFile(const Extent& e, size_t index) override;
		void handleDem(const Raster<coord_t>& dem, size_t index) override;
		void handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile) override;
		void cleanup() override;
		void reset() override;
		bool doThisProduct() override;
		std::string name() override;

		void describeInPdf(MetadataPdf& pdf) override;

		std::filesystem::path flightlineDir() const;

		// Sample retained for centerline / hull extraction. Public so the
		// file-scope helpers (convex hull, moving median, decimation) in
		// FlightlineHandler.cpp can name the type without friend declarations.
		struct Sample {
			coord_t x;
			coord_t y;
			double  t;   // GPS time
		};

	private:
		ParamGetter* _getter;

		struct Accumulator {
			std::vector<Sample> retained;        // thinned every Nth first return
			coord_t minX = std::numeric_limits<coord_t>::max();
			coord_t maxX = std::numeric_limits<coord_t>::lowest();
			coord_t minY = std::numeric_limits<coord_t>::max();
			coord_t maxY = std::numeric_limits<coord_t>::lowest();
			double  minTime = std::numeric_limits<double>::max();
			double  maxTime = std::numeric_limits<double>::lowest();
			size_t  pointCount = 0;              // first returns seen (drives thinning)
			bool    anyGpsTime = false;          // false for formats 0/2 where gpsTime is zero
		};

		std::unordered_map<uint16_t, std::unique_ptr<Accumulator>> _accumulators;
		std::mutex _mut;
		std::filesystem::path _gpkgFile;

		// Hard-coded thinning rate: retain one in every N first returns per source ID.
		// Picked to keep memory bounded (~80k samples per million first returns).
		static constexpr size_t kThinN = 100;

		// Moving-median window for centerline smoothing, in seconds.
		static constexpr double kSmoothingWindowSec = 0.5;

		// Approximate along-track decimation distance for centerline vertices, in meters.
		static constexpr double kDecimationDistMeters = 100.0;

		// Convert from output-CRS XY-linear units to meters when computing distances
		// for decimation; cached at prepareForRun.
		coord_t _xyToMeters = 1.0;

		// Summary populated at cleanup() for PDF + log.
		size_t _featuresWritten = 0;
		size_t _sourcesWithoutGpsTime = 0;
	};
}

#endif
