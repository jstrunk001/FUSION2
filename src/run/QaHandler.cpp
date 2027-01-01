#include"run_pch.hpp"
#include"QaHandler.hpp"
#include"LazuliController.hpp"
#include"..\parameters\LazuliParameters.hpp"

#include<algorithm>
#include<bitset>
#include<fstream>

namespace lazuli {

	HANDLER_REGISTER_DEFINITION(QaHandler);

	QaHandler::QaHandler(ParamGetter* p) : ProductHandler(p)
	{
		_getter = p;
	}

	void QaHandler::reset()
	{
		// std::mutex inside the handler blocks copy/move-assignment, so
		// re-initialize members explicitly instead of "*this = QaHandler(...)".
		_pulseCount10m.reset();
		_groundCount.reset();
		// Free the per-cell vectors — clear() doesn't release capacity for std::vector,
		// and these can be hundreds of MB at full-Idaho 10 m QA grid.
		std::vector<uint64_t>{}.swap(_flightlineBitmask);
		std::vector<std::vector<uint16_t>>{}.swap(_flightlineSpillover);
		_spilloverHighWatermark.store(0);
		_groundCellSizeLabel.clear();
		_summary = Summary{};
		_pulseDensityFile.clear();
		_groundReturnsFile.clear();
		_flightlineCountFile.clear();
		_summaryCsvFile.clear();
	}

	bool QaHandler::doThisProduct()
	{
		return _getter->doQaReport();
	}

	std::string QaHandler::name()
	{
		return "Acquisition QA Report";
	}

	std::filesystem::path QaHandler::qaDir() const
	{
		return parentDir() / "QualityAssurance";
	}

	// Renders cellsize as a short label used in the ground-returns filename.
	// Examples: "2m", "6ft". Preserves user intent ("did I run at 2 m or at 6 ft?")
	// without leaking unit-specific filenames into the QA output for users who
	// switch between metric and imperial.
	static std::string formatCellSizeLabel(coord_t cs, const LinearUnit& u)
	{
		std::ostringstream oss;
		// Round to integer if integer, else 2 decimals; matches existing Lazuli filename style.
		double rounded = std::round(cs * 100.0) / 100.0;
		if (std::abs(rounded - std::round(rounded)) < 1e-6) {
			oss << static_cast<long long>(std::round(rounded));
		}
		else {
			oss << rounded;
		}
		oss << (u.isConsistent(linearUnitPresets::meter) ? "m" : "ft");
		return oss.str();
	}

	void QaHandler::prepareForRun()
	{
		namespace fs = std::filesystem;
		// Short-circuit when the QA report is not requested — otherwise
		// `_pulseCount10m` is allocated unconditionally and `handlePoints`
		// loses its `if (!_pulseCount10m) return;` early-exit, dragging every
		// LAS point through the global `_flightlineMutex` and serialising the
		// 50-thread point pipeline on a single lock.
		if (!doThisProduct()) return;
		fs::create_directories(qaDir());

		// 10 m pulse-count raster: covers full project at QA-grid resolution.
		auto qa10 = _getter->qaAlign10m();
		_pulseCount10m = std::make_unique<Raster<metric_t>>(*qa10);

		if (_getter->doGroundReturnsRaster()) {
			auto gAlign = _getter->groundReturnAlign();
			_groundCount = std::make_unique<Raster<metric_t>>(*gAlign);
			coord_t userCellSize = _getter->outUnits().convertOneFromThis(
				gAlign->xres(), gAlign->crs().getXYLinearUnits().value_or(linearUnitPresets::unknownLinear));
			_groundCellSizeLabel = formatCellSizeLabel(userCellSize, _getter->outUnits());
		}

		// Pre-allocate flightline-tracking arrays at the QA-grid size, so handlePoints
		// can index without any map insert (no rehash, no global-mutex protection).
		// Per-cell access is serialized by the shared cellMutex pool, same as pulse
		// and ground updates above.
		const cell_t nCellQa = static_cast<cell_t>(qa10->ncell());
		_flightlineBitmask.assign(static_cast<size_t>(nCellQa), 0);
		_flightlineSpillover.assign(static_cast<size_t>(nCellQa), {});

		_pulseDensityFile = qaDir() / "PulseDensity_10m.tif";
		_groundReturnsFile = qaDir() / ("GroundReturns_" + _groundCellSizeLabel + ".tif");
		_flightlineCountFile = qaDir() / "Flightlines_10m.tif";
		_summaryCsvFile = qaDir() / "qa_summary.csv";
	}

	void QaHandler::handlePoints(const std::span<LasPoint>& points, const Extent& e, size_t index)
	{
		if (!_pulseCount10m) return;

		const Alignment& a10 = *_pulseCount10m;
		const bool doGround = static_cast<bool>(_groundCount);
		const Alignment* aGround = doGround ? static_cast<const Alignment*>(_groundCount.get()) : nullptr;

		for (const LasPoint& p : points) {
			// Cell in the 10 m QA grid: shared by pulse-density and flightline-count rasters.
			cell_t cell10 = a10.cellFromXYUnsafe(p.x, p.y);

			// Pulse density (clause 9.1.1): one count per first return.
			if (p.returnNumber == 1) {
				std::lock_guard lock{ _getter->cellMutex(cell10) };
				_pulseCount10m->atCellUnsafe(cell10).has_value() = true;
				_pulseCount10m->atCellUnsafe(cell10).value() += 1.0f;
			}

			// Ground returns (clause 9.1.2): one count per class==2 return, at user cellsize.
			if (doGround && p.classification == 2) {
				cell_t cellG = aGround->cellFromXYUnsafe(p.x, p.y);
				std::lock_guard lock{ _getter->cellMutex(cellG) };
				_groundCount->atCellUnsafe(cellG).has_value() = true;
				_groundCount->atCellUnsafe(cellG).value() += 1.0f;
			}

			// Flightline count (clause 9.1.3): distinct pointSourceID per 10 m cell.
			// BF-07: was a single global _flightlineMutex per point, which dragged
			// the entire 30+-thread point pipeline through one lock plus an
			// unordered_set insert for every spillover point. Switched to the
			// existing cellMutex pool (already used by pulse + ground above), with
			// flat pre-allocated per-cell storage. Spillover uniqueness is a
			// linear scan over std::vector<uint16_t>, which beats hashed set
			// lookup at the typical per-cell occupancy (~tens of IDs).
			{
				const uint16_t id = p.pointSourceID;
				std::lock_guard lock{ _getter->cellMutex(cell10) };
				if (id < 64) {
					_flightlineBitmask[cell10] |= (1ULL << id);
				}
				else {
					auto& vec = _flightlineSpillover[cell10];
					if (std::find(vec.begin(), vec.end(), id) == vec.end()) {
						vec.push_back(id);
						// Atomic max — accurate cross-thread without holding a
						// dedicated lock for this counter.
						size_t prev = _spilloverHighWatermark.load(std::memory_order_relaxed);
						while (vec.size() > prev &&
						       !_spilloverHighWatermark.compare_exchange_weak(
						           prev, vec.size(), std::memory_order_relaxed)) {}
					}
				}
			}
		}
	}

	void QaHandler::finishLasFile(const Extent& e, size_t index) {}
	void QaHandler::handleDem(const Raster<coord_t>& dem, size_t index) {}
	void QaHandler::handleCsmTile(const Raster<csm_t>& bufferedCsm, cell_t tile) {}

	void QaHandler::cleanup()
	{
		if (!_pulseCount10m) return;

		LazuliLogger& log = LazuliLogger::getLogger();
		log.setProgress("Writing acquisition QA report");

		const coord_t target = _getter->targetPulseDensity();
		const coord_t tol = _getter->pulseDensityTolerance();
		// BF-10: compliance is a MINIMUM-density check, not a band. Lidar
		// acquisitions with density >= target are good; "too dense" isn't a
		// quality failure. Previously the check was [target*(1-tol), target*(1+tol)]
		// which incorrectly marked high-density cells (typical for Idaho
		// acquisitions at 50-200 pulses/m^2 when target=16) as non-compliant.
		const coord_t minDensity = target * (1.0 - tol);

		// --- Pulse density ---
		// Convert per-cell first-return count to pulses per square meter.
		// BF-08: summary totals are scoped to cells with actual pulse coverage
		// (the previous behaviour counted every cell in the project bounding
		// box, dragging compliance to ~0.1%).
		// BF-09: a partially-covered edge cell has artificially low pulse
		// density that doesn't reflect actual acquisition quality. Exclude
		// edge cells from compliance via a 4-connectivity morphological
		// erosion: a cell is "interior" only if it AND all four N/S/E/W
		// neighbors have pulses > 0. Interior holes (very rare) follow the
		// same rule and are also excluded — acceptable since they're either
		// real coverage gaps or single-cell artefacts.
		// BF-05 zero-fill for visualization is preserved on the raster.
		const Alignment& a10 = *_pulseCount10m;
		const auto xyUnit = a10.crs().getXYLinearUnits().value_or(linearUnitPresets::unknownLinear);
		const coord_t xres_m = linearUnitPresets::meter.convertOneToThis(a10.xres(), xyUnit);
		const coord_t yres_m = linearUnitPresets::meter.convertOneToThis(a10.yres(), xyUnit);
		const coord_t cellArea_m2 = xres_m * yres_m;
		const rowcol_t nrow10 = a10.nrow();
		const rowcol_t ncol10 = a10.ncol();
		const size_t ncell10 = static_cast<size_t>(a10.ncell());

		// Pass 1: build a coverage mask (1 byte/cell, ~108 MB at Idaho-scale).
		std::vector<uint8_t> hasPulse(ncell10, 0);
		for (size_t i = 0; i < ncell10; ++i) {
			auto v = _pulseCount10m->atCellUnsafe(static_cast<cell_t>(i));
			hasPulse[i] = (v.has_value() && v.value() > 0) ? 1 : 0;
		}

		// Pass 2: compute interior mask from coverage mask. interior[c] iff
		// hasPulse[c] AND all 4 neighbors have pulses (out-of-bounds = no
		// pulse, so border cells of the raster are automatically edge).
		std::vector<uint8_t> interior(ncell10, 0);
		for (rowcol_t r = 0; r < nrow10; ++r) {
			for (rowcol_t c = 0; c < ncol10; ++c) {
				const cell_t cell = a10.cellFromRowColUnsafe(r, c);
				if (!hasPulse[cell]) continue;
				const bool n = (r > 0)            && hasPulse[a10.cellFromRowColUnsafe(r - 1, c)];
				const bool s = (r + 1 < nrow10)   && hasPulse[a10.cellFromRowColUnsafe(r + 1, c)];
				const bool w = (c > 0)            && hasPulse[a10.cellFromRowColUnsafe(r, c - 1)];
				const bool e = (c + 1 < ncol10)   && hasPulse[a10.cellFromRowColUnsafe(r, c + 1)];
				interior[cell] = (n && s && w && e) ? 1 : 0;
			}
		}

		// Pass 3: density + compliance counting on the interior set only.
		Raster<metric_t> pulseDensity = *_pulseCount10m;
		for (cell_t c : CellIterator(pulseDensity)) {
			auto v = pulseDensity.atCellUnsafe(c);
			if (!v.has_value()) {
				// Outside pulse coverage. BF-05 zero-fill for visualization.
				pulseDensity.atCellUnsafe(c).has_value() = true;
				pulseDensity.atCellUnsafe(c).value() = 0;
				continue;
			}
			const metric_t d = v.value() / static_cast<metric_t>(cellArea_m2);
			pulseDensity.atCellUnsafe(c).value() = d;
			if (interior[c]) {
				++_summary.pulseCellsTotal;
				if (d >= static_cast<metric_t>(minDensity)) {
					++_summary.pulseCellsCompliant;
				}
			} else {
				++_summary.pulseCellsEdgeExcluded;
			}
		}
		writeRasterLogErrors(_pulseDensityFile, pulseDensity);

		// --- Ground returns ---
		// BF-08 + BF-09: "void" = a cell whose parent 10 m pulse cell is in
		// the interior set (pulses there AND in all 4 neighbors). This
		// excludes partial-coverage edge cells where missing class-2 returns
		// could be a coverage artefact rather than a real void.
		// BF-05 zero-fill for the rendered raster is applied independently.
		if (_groundCount) {
			const Alignment& aGround = *_groundCount;
			for (cell_t c : CellIterator(aGround)) {
				// Determine if this ground cell is in the interior set via its
				// parent 10 m cell. Bounds-check XY first so a ground cell
				// outside the pulse-density grid doesn't produce a garbage
				// cell index from cellFromXYUnsafe.
				const coord_t x = aGround.xFromCell(c);
				const coord_t y = aGround.yFromCell(c);
				bool inInterior = false;
				if (x >= a10.xmin() && x <= a10.xmax() &&
				    y >= a10.ymin() && y <= a10.ymax()) {
					const cell_t cell10 = a10.cellFromXYUnsafe(x, y);
					if (cell10 >= 0 && static_cast<size_t>(cell10) < ncell10) {
						inInterior = (interior[cell10] != 0);
					}
				}
				auto v = _groundCount->atCellUnsafe(c);
				if (inInterior) {
					++_summary.groundCellsTotal;
					if (!v.has_value() || v.value() == 0) {
						++_summary.groundVoidCells;
					}
				}
				// BF-05 zero-fill (visualization only) for every empty cell.
				if (!v.has_value()) {
					_groundCount->atCellUnsafe(c).has_value() = true;
					_groundCount->atCellUnsafe(c).value() = 0;
				}
			}
			writeRasterLogErrors(_groundReturnsFile, *_groundCount);
		}

		// --- Flightline count ---
		// Walk the flat per-cell arrays (BF-07). Empty cells (no bitmask bits
		// set AND empty spillover vector) are skipped — those cells got no
		// returns and have no flightline coverage.
		Raster<metric_t> flCount{ a10 };
		const size_t n = _flightlineBitmask.size();
		for (size_t i = 0; i < n; ++i) {
			const uint64_t bits = _flightlineBitmask[i];
			const size_t spillCount = _flightlineSpillover[i].size();
			if (bits == 0 && spillCount == 0) continue;
			// std::bitset<64>::count is guaranteed constant-time and portable.
			const size_t count = std::bitset<64>(bits).count() + spillCount;
			const cell_t c = static_cast<cell_t>(i);
			flCount.atCellUnsafe(c).has_value() = true;
			flCount.atCellUnsafe(c).value() = static_cast<metric_t>(count);
		}
		for (cell_t c : CellIterator(flCount)) {
			auto v = flCount.atCellUnsafe(c);
			if (!v.has_value()) continue;
			++_summary.flightlineCellsTotal;
			if (v.value() >= 2.0f) {
				++_summary.flightlineCellsMultiple;
			}
		}
		writeRasterLogErrors(_flightlineCountFile, flCount);

		// --- Summary CSV ---
		try {
			std::ofstream csv(_summaryCsvFile);
			csv << "metric,value,total_cells,note\n";
			const double pulsePct = _summary.pulseCellsTotal == 0 ? 0.0
				: 100.0 * static_cast<double>(_summary.pulseCellsCompliant)
					/ static_cast<double>(_summary.pulseCellsTotal);
			const double groundVoidPct = _summary.groundCellsTotal == 0 ? 0.0
				: 100.0 * static_cast<double>(_summary.groundVoidCells)
					/ static_cast<double>(_summary.groundCellsTotal);
			const size_t totalDataCells = _summary.pulseCellsTotal + _summary.pulseCellsEdgeExcluded;
			// Section 1: coverage / denominators (raw cell counts).
			csv << "total_data_cells," << totalDataCells
				<< "," << totalDataCells
				<< ",10m cells with at least one pulse (includes partial-coverage edge cells)\n";
			csv << "interior_data_cells," << _summary.pulseCellsTotal
				<< "," << _summary.pulseCellsTotal
				<< ",10m cells with pulses AND all 4 N/S/E/W neighbors covered; the denominator for pulse-density compliance\n";
			csv << "edge_cells_excluded," << _summary.pulseCellsEdgeExcluded
				<< "," << _summary.pulseCellsEdgeExcluded
				<< ",10m cells with pulses but a missing N/S/E/W neighbor; excluded from compliance to avoid partial-coverage bias\n";
			// Section 2: pulse-density compliance (interior denominator).
			csv << "pulse_density_compliant_cells," << _summary.pulseCellsCompliant
				<< "," << _summary.pulseCellsTotal
				<< ",interior cells with density >= " << (target * (1.0 - tol))
				<< " pulses/m^2; denominator = interior_data_cells\n";
			csv << "pulse_density_compliance_pct," << pulsePct
				<< "," << _summary.pulseCellsTotal
				<< ",target>=" << target << " pulses/m^2 (tol -" << (100.0 * tol)
				<< "%); compliant = density >= " << (target * (1.0 - tol))
				<< " pulses/m^2; denominator = interior_data_cells\n";
			// Section 3: ground returns.
			csv << "ground_void_cells," << _summary.groundVoidCells
				<< "," << _summary.groundCellsTotal
				<< ",cellsize=" << _groundCellSizeLabel
				<< "; cells with zero class-2 returns; denominator = ground cells whose parent 10m cell is interior\n";
			csv << "ground_void_pct," << groundVoidPct
				<< "," << _summary.groundCellsTotal
				<< ",cellsize=" << _groundCellSizeLabel
				<< "; denominator = ground cells whose parent 10m cell is interior\n";
			// Section 4: flightline overlap.
			csv << "multi_flightline_cells," << _summary.flightlineCellsMultiple
				<< "," << _summary.flightlineCellsTotal
				<< ",cells with >=2 distinct point source IDs; denominator = cells with flightline coverage\n";
			csv.close();
		}
		catch (...) {
			log.logWarning("Failed to write QA summary CSV: " + _summaryCsvFile.string());
		}

		const size_t spilloverHWM = _spilloverHighWatermark.load();
		if (spilloverHWM > 0) {
			log.logMessage("QA flightline counter used spillover storage; high-watermark = "
				+ std::to_string(spilloverHWM) + " IDs in one cell");
		}
	}

	void QaHandler::describeInPdf(MetadataPdf& pdf)
	{
		if (!doThisProduct()) return;
		pdf.newPage();
		pdf.writePageTitle("Acquisition Quality Assurance");

		pdf.writeTextBlockWithWrap(
			"This section is produced by Lazuli's acquisition QA pipeline (Cat 33) and corresponds to the "
			"three QA rasters and tabular summary called for by the vendor delivery clause: a 10 m pulse-"
			"density raster, an editable-cellsize ground-returns raster, and a 10 m distinct-flightline-"
			"count raster. The summary CSV qa_summary.csv contains the same three numbers in a "
			"machine-readable form.");
		pdf.blankLine();

		// --- Pulse density ---
		pdf.writeSubsectionTitle(_pulseDensityFile.filename().string());
		std::stringstream sPulse;
		const coord_t minDensityPdf = _getter->targetPulseDensity()
			* (1.0 - _getter->pulseDensityTolerance());
		sPulse << "Pulses per square meter, counted as first returns divided by the 10 m cell area. "
			<< "Target: at least " << _getter->targetPulseDensity()
			<< " pulses/m^2 (tolerance -" << (100.0 * _getter->pulseDensityTolerance())
			<< "% gives a minimum of " << minDensityPdf << " pulses/m^2). "
			<< "Compliant cells (density >= minimum): " << _summary.pulseCellsCompliant
			<< " of " << _summary.pulseCellsTotal << " interior cells";
		if (_summary.pulseCellsTotal > 0) {
			sPulse << " ("
				<< (100.0 * static_cast<double>(_summary.pulseCellsCompliant)
					/ static_cast<double>(_summary.pulseCellsTotal))
				<< "%)";
		}
		sPulse << ". Only interior cells (pulses present in the cell AND in all four N/S/E/W neighbors) "
			<< "are counted; " << _summary.pulseCellsEdgeExcluded
			<< " edge cells were excluded to avoid partial-coverage bias.";
		pdf.writeTextBlockWithWrap(sPulse.str());
		pdf.blankLine();

		// --- Ground returns ---
		if (_groundCount) {
			pdf.writeSubsectionTitle(_groundReturnsFile.filename().string());
			std::stringstream sGround;
			const double groundVoidPctPdf = _summary.groundCellsTotal == 0 ? 0.0
				: 100.0 * static_cast<double>(_summary.groundVoidCells)
					/ static_cast<double>(_summary.groundCellsTotal);
			sGround << "Count of ASPRS class-2 (ground) returns per " << _groundCellSizeLabel
				<< " cell. Void cells (zero ground returns): "
				<< _summary.groundVoidCells << " of " << _summary.groundCellsTotal
				<< " interior cells (" << groundVoidPctPdf << "%). A ground cell is 'interior' "
				<< "if its parent 10 m pulse cell has pulses AND all four N/S/E/W neighbors have "
				<< "pulses — partial-coverage edge cells are excluded so a missing class-2 return "
				<< "there isn't reported as a void.";
			pdf.writeTextBlockWithWrap(sGround.str());
			pdf.blankLine();
		}
		else {
			pdf.writeSubsectionTitle("Ground returns raster");
			pdf.writeTextBlockWithWrap(
				"The ground-returns raster was not produced for this run (toggle off in QA settings).");
			pdf.blankLine();
		}

		// --- Flightline count ---
		pdf.writeSubsectionTitle(_flightlineCountFile.filename().string());
		std::stringstream sFL;
		sFL << "Distinct LAS pointSourceID values present in each 10 m cell. "
			<< "Cells with two or more flightlines: " << _summary.flightlineCellsMultiple
			<< " of " << _summary.flightlineCellsTotal << ".";
		const size_t spilloverHWM = _spilloverHighWatermark.load();
		if (spilloverHWM > 0) {
			sFL << " A small number of cells contained more than 64 distinct source IDs; "
				<< "spillover storage was used (high watermark = " << spilloverHWM
				<< " in one cell).";
		}
		pdf.writeTextBlockWithWrap(sFL.str());
		pdf.blankLine();
	}
}
