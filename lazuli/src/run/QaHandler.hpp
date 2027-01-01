#pragma once
#ifndef LP_QAHANDLER_H
#define LP_QAHANDLER_H

#include"ProductHandler.hpp"
#include<atomic>
#include<vector>

namespace lazuli {

	// Cat 33: Acquisition QA Report handler.
	//
	// Produces the three rasters required by vendor delivery clause 9.1, plus
	// a tabular summary CSV and a PDF QA chapter. Coexists with all other
	// handlers; emits no outputs and consumes no points when the QA report
	// toggle is off.
	//
	// Outputs (under <out>/QualityAssurance/):
	//   - PulseDensity_10m.tif   (pulses/m^2; first returns / cell-area-m^2)
	//   - GroundReturns_<N>m.tif (count of classification==2 returns; optional)
	//   - Flightlines_10m.tif    (distinct pointSourceID count via uint64
	//                             bitmask + vector<uint16_t> spillover)
	//   - qa_summary.csv         (compliance %, void cells, multi-flightline cells)
	class QaHandler : public ProductHandler {
	public:
		using ParamGetter = QaParameterGetter;
		QaHandler(ParamGetter* p);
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

		std::filesystem::path qaDir() const;

	private:
		ParamGetter* _getter;

		// Counting rasters. Allocated only at prepareForRun() when the report
		// is enabled; deallocated at cleanup. Per-cell writes are serialized by
		// _getter->cellMutex(cell), the same mechanism the older handlers used
		// before Cat 9 introduced TiledMetricRaster.
		std::unique_ptr<Raster<metric_t>> _pulseCount10m;
		std::unique_ptr<Raster<metric_t>> _groundCount;

		// Flightline tracking: flat per-cell arrays pre-allocated to the QA-grid
		// size at prepareForRun(). Updates are serialized by the existing
		// _getter->cellMutex(cell) pool — same per-cell sharding the pulse and
		// ground rasters in this same function already use. The previous
		// implementation locked a single global mutex per point and inserted into
		// an unordered_map (plus unordered_set for the spillover path); with
		// hundreds of pointSourceIDs in typical acquisitions the spillover map
		// path dominated and the global mutex serialized the entire QA stage.
		// Memory cost at full-Idaho 10 m: ~144 MB for the bitmask + ~432 MB for
		// the spillover vectors (mostly-empty std::vector<uint16_t> headers).
		// _spilloverHighWatermark is atomic so we can update it without holding
		// any single lock.
		std::vector<uint64_t> _flightlineBitmask;
		std::vector<std::vector<uint16_t>> _flightlineSpillover;
		std::atomic<size_t> _spilloverHighWatermark{ 0 };

		// Cached label for the ground-returns filename, e.g. "2m" or "6ft".
		std::string _groundCellSizeLabel;

		// Computed at cleanup() for the PDF + CSV.
		// All cell counts are scoped to the "interior" cell set: cells with
		// pulses where all four 4-connected neighbors also have pulses.
		// Edge cells (any of those neighbors has no pulses) are excluded so
		// partial-coverage cells don't pollute compliance / void rates.
		// pulseCellsEdgeExcluded reports the size of that excluded set.
		struct Summary {
			size_t pulseCellsCompliant = 0;
			size_t pulseCellsTotal = 0;
			size_t pulseCellsEdgeExcluded = 0;
			size_t groundCellsTotal = 0;
			size_t groundVoidCells = 0;
			size_t flightlineCellsTotal = 0;
			size_t flightlineCellsMultiple = 0;
		};
		Summary _summary;

		std::filesystem::path _pulseDensityFile;
		std::filesystem::path _groundReturnsFile;
		std::filesystem::path _flightlineCountFile;
		std::filesystem::path _summaryCsvFile;
	};
}

#endif
