#include"run_pch.hpp"
#include"LazuliController.hpp"
#include"AllHandlers.hpp"
#include"..\parameters\LazuliParameters.hpp"
#include"..\parameters\AoIParameter.hpp"
#include"..\parameters\LasFileParameter.hpp"
#include"..\utils\MetadataPdf.hpp"
#include"..\utils\VertUnitsCheck.hpp"
#include"..\utils\CrsValidator.hpp"
#include"..\utils\AoiClipper.hpp"

#include<fstream>


namespace chr = std::chrono;
namespace fs = std::filesystem;

#define LAZULI_CHECK_ABORT_AND_DEALLOC \
if (_needAbort) { \
	LazuliLogger::getLogger().logMessage("Aborting"); \
	parameterManager().cleanAfterRun(); \
	LazuliLogger::getLogger().setProgress("Aborted",0,false); \
	_isRunning = false; \
	log.closeLogFile(); \
	return false; \
}
#define LAZULI_CHECK_ABORT \
if (_needAbort) { \
	return; \
}

namespace lazuli {

	LazuliController::LazuliController()
	{
		for (ProductHandler* handler : HandlerRegistrar::get()) {
			handler->reset();
        }
	}
	int LazuliController::exitCode() const
	{
		return _exitCode;
	}

	bool LazuliController::processFullArea()
	{
		_exitCode = 1;
		bool isComplete = _processArea();
		return isComplete;
	}

	bool LazuliController::_processArea()
	{
		_isRunning = true;
		LazuliLogger& log = LazuliLogger::getLogger();
		ParameterManager& pm = parameterManager();

		std::filesystem::path outfolder = pm.outFolder();
		std::filesystem::path logFile = outfolder / "processingLog.txt";
		log.setLogFile(logFile);

		DiagnosticGeopackage& dgp = DiagnosticGeopackage::get();
		dgp.open(outfolder / "lazuli_diagnostics.gpkg", pm);

#if LAZULI_HANDLE_ERRORS
		try {
#endif
			PJ* test_proj = proj_create(ProjContextByThread::get(), "EPSG:2927");
			if (test_proj == nullptr) {
				log.logError("proj.db not loaded");
				sendAbortSignal();
			}
			else {
				proj_destroy(test_proj);
#ifndef NDEBUG
				log.logMessage("proj.db successfully loaded");
#endif
			}
			LAZULI_CHECK_ABORT_AND_DEALLOC;

			if (!pm.prepareForRun()) {
				sendAbortSignal();
			}
			LAZULI_CHECK_ABORT_AND_DEALLOC;

			// Persist the run configuration as the first action after parameters
			// are validated. Must precede any work that may abort, including the
			// map-preview and check-units short-circuits below and the DGP/CRS
			// work, so the user always has a RunParameters/ record of what was
			// attempted, even on failure.
			log.setProgress("Writing run parameters");
			writeParams();
			LAZULI_CHECK_ABORT_AND_DEALLOC;

			// Map-preview short-circuit: prepareForRun() has populated layout,
			// lasExtents, and demExtents — exactly the data the GUI Map tab
			// needs. Skip product handlers and cleanAfterRun so layout stays
			// alive for the map cache to snapshot.
			if (pm.isMapPreviewMode()) {
				log.setProgress("Map preview ready", 0, false);
				_isRunning = false;
				log.closeLogFile();
				_exitCode = 0;
				return true;
			}

			// Vertical units diagnostic — runs in all modes
			if (pm.isCheckUnitsMode()) {
				log.setProgress("Vertical-units diagnostic");
				VertUnitsCheck::runDiagnostic(pm);
				dgp.close();
				pm.cleanAfterRun();
				log.setProgress("Vertical units check complete", 0, false);
				_isRunning = false;
				log.closeLogFile();
				_exitCode = 0;
				return true;
			}
			log.setProgress("Vertical-units consistency check");
			VertUnitsCheck::warnIfMismatch(pm);

			log.setProgress("Writing GPKG: project config");
			dgp.writeProjectConfig(pm);
			log.setProgress("Writing GPKG: LAS file extents");
			dgp.writeLasFiles(pm);
			log.setProgress("Writing GPKG: DTM file extents");
			dgp.writeDtmFiles(pm);
			log.setProgress("Writing GPKG: processing-tile layout");
			dgp.writeProcessingTiles(pm);

			// Cat 8A + 8C + 8D — per-LAS CRS checks (after las_files layer populated)
			log.setProgress("Validating per-LAS CRS metadata");
			CrsValidator::checkLasCrs(pm);
			// Cat 8B — neighbor spatial consistency (after processing_tiles layer populated)
			log.setProgress("Checking tile-neighbor CRS consistency");
			CrsValidator::checkTileNeighbors(pm);
			// Cat 8G — aggregate validation summary
			log.setProgress("Writing CRS validation summary");
			CrsValidator::writeSummary(pm);

			LAZULI_CHECK_ABORT_AND_DEALLOC;

			if (pm.doTopo()) {
				log.logMessage("Note: terrain products are now computed by FUSION2 topometrics.");
			}
			if (pm.doCsmMetrics()) {
				log.logMessage("Note: canopy surface summary metrics are now computed by FUSION2 canopystats.");
			}
			if (pm.doPointMetrics()) {
				log.logMessage("Note: point metrics are now computed by FUSION2 gridmetrics and pipeline.");
			}

			for (ProductHandler* handler : HandlerRegistrar::get()) {
				if (handler->doThisProduct()) {
					log.setProgress("Preparing " + handler->name());
					handler->prepareForRun();
				}
            }
			log.setProgress("Building metadata PDF");
			buildMetadata(); //this call has to happen in between preparing for the run and cleaning up

			log.setNThread(pm.nThread());
			_initInputFiles();

			const bool isBlockChild = false;
			const Extent blockReadExtent;
			std::vector<size_t> activeLasIndices;
			if (isBlockChild) {
				for (size_t i = 0; i < pm.lasExtents().size(); ++i) {
					Extent e = pm.lasExtents()[i];
					if (e.overlapsUnsafe(blockReadExtent)) {
						activeLasIndices.push_back(i);
					}
					else {
						log.setInputFileStatus(i, InputFileStatus::Skipped, 0, "outside block");
					}
				}
			}
			else {
				activeLasIndices.resize(pm.lasExtents().size());
				for (size_t i = 0; i < activeLasIndices.size(); ++i) activeLasIndices[i] = i;
			}

			log.setProgress(pm.isRasterMode() ? "Processing Raster Files" : "Processing LAS Files", (int)activeLasIndices.size());
			uint64_t soFar = 0;
			std::vector<std::thread> threads;
			auto lasThreadFunc = [&]() {
				_distributeWork(soFar, activeLasIndices.size(), [&](size_t idx) {this->lasThread(activeLasIndices[idx]); }, pm.globalMutex());
			};
			for (int i = 0; i < pm.nThread(); ++i) {
				threads.push_back(std::thread(lasThreadFunc));
			}
			for (int i = 0; i < pm.nThread(); ++i) {
				threads[i].join();
			}
			LAZULI_CHECK_ABORT_AND_DEALLOC;


			// Pre-filter to valid cells only — avoids O(N) empty-tile dispatch for sparse footprints (3D)
			std::vector<cell_t> validTiles;
			for (cell_t cell : CellIterator(*pm.layout())) {
				if (!pm.layout()->atCellUnsafe(cell).has_value()) {
					continue;
				}
				if (isBlockChild && !pm.layout()->extentFromCell(cell).overlapsUnsafe(blockReadExtent)) {
					continue;
				}
				validTiles.push_back(cell);
			}

			log.setProgress("Processing Tiles", (int)validTiles.size());
			log.initTileMap((int)pm.layout()->nrow(), (int)pm.layout()->ncol());
			// Mark all valid tiles as Pending so the map shows gray before processing begins
			for (cell_t cell : CellIterator(*pm.layout())) {
				if (pm.layout()->atCellUnsafe(cell).has_value()) {
					log.setTileStatus(static_cast<size_t>(cell), TileStatus::Pending);
				}
			}
			soFar = 0;
			threads.clear();
			auto tileThreadFunc = [&]() {
				_distributeWork(soFar, validTiles.size(), [&](cell_t idx) {this->tileThread(validTiles[idx]); }, pm.globalMutex());
			};
			for (int i = 0; i < pm.nThread(); ++i) {
				threads.push_back(std::thread(tileThreadFunc));
			}
			for (int i = 0; i < pm.nThread(); ++i) {
				threads[i].join();
			}
			LAZULI_CHECK_ABORT_AND_DEALLOC;

			log.setProgress("Finalizing product outputs");
			cleanUp();
			LAZULI_CHECK_ABORT_AND_DEALLOC;

			// Append the per-tile final-status map to the metadata PDF and re-save.
			// Must happen after tile processing (so statuses are populated) but does not
			// need any per-handler state, so order vs. AOI clip below doesn't matter.
			log.setProgress("Writing FINAL metadata PDF");
			finalizeMetadata();

			// 13G — AOI clip pass: clip all output .tif files to the hard polygon boundary
			{
				AoIParameter& aoi = pm.getParam<AoIParameter>();
				if (aoi.doClip() && !aoi.aoiPolysNoBuf().empty()) {
					log.setProgress("Clipping outputs to AOI polygons");
					AoiClipper::run(aoi.aoiPolysNoBuf(), pm.outFolder());
				}
			}
			LAZULI_CHECK_ABORT_AND_DEALLOC;

			_exitCode = _reportOutcome();

			log.setProgress("Releasing parameter resources");
			pm.cleanAfterRun();

			log.setProgress("Closing diagnostic GeoPackage");
			dgp.close();

			log.setProgress(_exitCode == 0 ? "Done!" : "Done, with failures", 0, false);
			_isRunning = false;
			log.closeLogFile();
			return true;
#if LAZULI_HANDLE_ERRORS
		}
		catch (const std::bad_alloc&) {
			log.logError("Fatal error: out of memory. Use fewer threads, or process the project in blocks (--block-size).");
			_needAbort = true;
			LAZULI_CHECK_ABORT_AND_DEALLOC;
			return false;
		}
		catch (const std::exception& e) {
			log.logError("Fatal error: " + std::string(e.what()));
			log.logMessage("Please report this bug at https://github.com/jstrunk001/lazuli/issues");
			_needAbort = true;
			LAZULI_CHECK_ABORT_AND_DEALLOC;
			log.closeLogFile();
			return false;
		}
#endif
	}

	bool LazuliController::isRunning() const
	{
		return _isRunning;
	}

	void LazuliController::sendAbortSignal()
	{
		_needAbort = true;
	}

	void LazuliController::writeParams() const
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		ParameterManager& pm = parameterManager();

		fs::path paramDir = pm.outFolder() / "RunParameters";
		fs::create_directories(paramDir);

		std::ofstream fullParams{ paramDir / "FullParameters.ini" };
		if (!fullParams) {
			log.logWarning("Could not open " + (paramDir / "FullParameters.ini").string() + " for writing");
		}
		else {
			pm.writeOptions(fullParams, ParamCategory::data);
			pm.writeOptions(fullParams, ParamCategory::process);
			pm.writeOptions(fullParams, ParamCategory::computer);
			
		}

		std::ofstream runAndComp{ paramDir / "ProcessingAndComputerParameters.ini" };
		if (!runAndComp) {
			log.logWarning("Could not open " + (paramDir / "ProcessingAndComputerParameters.ini").string() + " for writing");
		}
		else {
			pm.writeOptions(runAndComp, ParamCategory::process);
			pm.writeOptions(runAndComp, ParamCategory::computer);
		}

		std::ofstream data{ paramDir / "DataParameters.ini" };
		if (!data) {
			log.logWarning("Could not open " + (paramDir / "DataParameters.ini").string() + " for writing");
		}
		else {
			pm.writeOptions(data, ParamCategory::data);
		}

		std::ofstream metric{ paramDir / "ProcessingParameters.ini" };
		if (!metric) {
			log.logWarning("Could not open " + (paramDir / "ProcessingParameters.ini").string() + " for writing");
		}
		else {
			pm.writeOptions(metric, ParamCategory::process);
		}

		std::ofstream computer{ paramDir / "ComputerParameters.ini" };
		if (!computer) {
			log.logWarning("Could not open " + (paramDir / "ComputerParameters.ini").string() + " for writing");
		}
		else {
			pm.writeOptions(computer, ParamCategory::computer);
		}
	}

	static void writeSplashPage(MetadataPdf& pdf) {
		pdf.newPage();
		auto displayText = [&](const std::string& text, HPDF_REAL fontSize, bool bold) {
			pdf.writeCenterAlignedTextLine(text,
				bold ? pdf.boldFont() : pdf.normalFont(),
				fontSize);
		};

		displayText(parameterManager().name(), 24.f, true);
		displayText("Processed Using", 12.f, false);
		displayText("Lazuli Version " + std::to_string(LAZULI_VERSION_MAJOR) + "." + std::to_string(LAZULI_VERSION_MINOR),
			18.f, true);

		time_t t = std::time(nullptr);
		tm buf;
		localtime_s(&buf, &t);
		std::stringstream ss;
		ss << std::put_time(&buf, "%B %e, %Y") << std::endl;
		displayText(ss.str(), 16, false);
	}

	static void writeIniDescription(MetadataPdf& pdf) {
		pdf.newPage();

		pdf.writePageTitle("RunParameters Folder");

		pdf.writeTextBlockWithWrap(
			"The RunParameters folder contains files that have the full details of this run, which can be loaded into Lazuli to"
			" duplicate part or all of this run."
		);

		auto describeIni = [&](const std::string& header, const std::string& block) {
			pdf.writeSubsectionTitle(header);
			pdf.writeTextBlockWithWrap(block);
		};

		describeIni("FullParameters.ini", "FullParameters.ini contains all parameters used in this run. "
			"Loading it will allow you to duplicate it precisely.");
		describeIni("DataParameters.ini", "DataParameters.ini contains the parameters that describe the input data "
			"of the run. Loading it will allow you to process the same data with new options.");
		describeIni("ProcessingParameters.ini", "ProcessingParameters.ini contains the parameters that describe the method "
			"by which the data was processed. Loading it will allow you to process a new dataset with the same methods.");
		describeIni("ComputerParameters.ini", "ComputerParameters.ini contains the parameters which are specific to the computer "
			"on which the run was performed. Loading it will allow you to perform runs on the same computer without needing to re-set them.");
		describeIni("ProcessingAndComputerParameters.ini", "ProcessingAndComputerParameters.ini contains all parameters "
			"in either ComputerParameters.ini or ProcessingParameters.ini. It's like a profile for how you process lidar, which you "
			"can apply to new datasets.");
	}

	void LazuliController::_writeMetadataContent(MetadataPdf& pdf) const
	{
		ParameterManager& pm = parameterManager();

		writeSplashPage(pdf);
		writeIniDescription(pdf);
		pm.describeParameters(pdf);

		for (ProductHandler* handler : HandlerRegistrar::get()) {
			if (handler->doThisProduct()) {
				handler->describeInPdf(pdf);
			}
		}

		// CRS inventory + vertical-units diagnostic. Runs regardless of which
		// products are enabled, so projection problems are visible in the PDF
		// even when QA is off.
		CrsValidator::describeInPdf(pdf, pm);
		VertUnitsCheck::describeInPdf(pdf, pm);
	}

	void LazuliController::buildMetadata() const
	{
		ParameterManager& pm = parameterManager();

		MetadataPdf pdf;
		_writeMetadataContent(pdf);
		_addProjectMapPage(pdf);

		namespace fs = std::filesystem;
		std::string name = pm.name().size() ? pm.name() + "_" : "";
		_metadataPdfPath      = pm.outFolder() / (name + "Lazuli_Metadata.pdf");
		_metadataPdfFinalPath = pm.outFolder() / (name + "Lazuli_Metadata_FINAL.pdf");
		if (fs::exists(_metadataPdfPath)) {
			fs::remove(_metadataPdfPath);
		}
		// Save now so a mid-run crash still leaves a usable metadata file (with the
		// project map but without the final-status map). finalizeMetadata() emits a
		// second PDF (_FINAL suffix) that adds the run-failures summary and the
		// per-tile final-status map page.
		pdf.writeToFile(_metadataPdfPath.string());
	}

	void LazuliController::finalizeMetadata() const
	{
		if (_metadataPdfFinalPath.empty()) {
			return;
		}

		// The FINAL PDF uses a fresh MetadataPdf (separate HPDF_Doc from the
		// partial save), so map pages here are first-and-only in their doc and
		// don't run into the older "two beginMapPage calls in one doc" libharu
		// failure. Two map pages bookend the report: per-tile status colors at
		// end-of-run, followed by the project extents map for orientation.
		MetadataPdf pdf;
		_writeMetadataContent(pdf);
		_addRunFailuresSummary(pdf);
		_addFinalStatusMapPage(pdf);
		_addProjectMapPage(pdf);

		namespace fs = std::filesystem;
		if (fs::exists(_metadataPdfFinalPath)) {
			fs::remove(_metadataPdfFinalPath);
		}
		pdf.writeToFile(_metadataPdfFinalPath.string());
	}

	namespace {
		// Color triple for a tile status, returned as RGB in [0,1].
		struct StatusColor { float r, g, b; };
		StatusColor colorForStatus(TileStatus s) {
			switch (s) {
			case TileStatus::Pending:    return { 0.47f, 0.47f, 0.47f }; // gray
			case TileStatus::Processing: return { 1.00f, 0.78f, 0.00f }; // yellow
			case TileStatus::Complete:   return { 0.00f, 0.78f, 0.31f }; // green
			case TileStatus::NoData:     return { 0.24f, 0.31f, 0.47f }; // dark blue
			case TileStatus::Failed:     return { 0.86f, 0.16f, 0.16f }; // red
			default:                     return { 0.16f, 0.16f, 0.16f }; // very dark gray
			}
		}
	}

	void LazuliController::_addProjectMapPage(MetadataPdf& pdf) const
	{
		ParameterManager& pm = parameterManager();
		auto layout = pm.layout();
		if (!layout || layout->ncell() == 0) {
			return;
		}

		// Zoom to the processing tile grid extent, per spec.
		double wxmin = layout->xmin();
		double wxmax = layout->xmax();
		double wymin = layout->ymin();
		double wymax = layout->ymax();

		pdf.beginMapPage("Project Map", wxmin, wxmax, wymin, wymax);

		// Lidar files (blue outlines) — drawn first so other layers sit on top.
		size_t nLas = 0;
		for (const Extent& e : pm.lasExtents()) {
			pdf.drawMapRect(e.xmin(), e.xmax(), e.ymin(), e.ymax(),
			                0.20f, 0.40f, 0.80f, 0.4f, false);
			++nLas;
		}

		// DTM files (orange/brown outlines).
		size_t nDem = 0;
		for (const Extent& e : pm.demExtents()) {
			pdf.drawMapRect(e.xmin(), e.xmax(), e.ymin(), e.ymax(),
			                0.85f, 0.45f, 0.10f, 0.4f, false);
			++nDem;
		}

		// Processing tiles (gray outlines) on top.
		size_t nTiles = 0;
		for (cell_t cell : CellIterator(*layout)) {
			if (!layout->atCellUnsafe(cell).has_value()) continue;
			Extent te = layout->extentFromCell(cell);
			pdf.drawMapRect(te.xmin(), te.xmax(), te.ymin(), te.ymax(),
			                0.35f, 0.35f, 0.35f, 0.25f, false);
			++nTiles;
		}

		pdf.drawMapLegendEntry("Processing Tiles (" + std::to_string(nTiles) + ")",
		                       0.35f, 0.35f, 0.35f, false);
		pdf.drawMapLegendEntry("Lidar Files (" + std::to_string(nLas) + ")",
		                       0.20f, 0.40f, 0.80f, false);
		pdf.drawMapLegendEntry("DTM Files (" + std::to_string(nDem) + ")",
		                       0.85f, 0.45f, 0.10f, false);
		pdf.endMapPage();
	}

	void LazuliController::_addFinalStatusMapPage(MetadataPdf& pdf) const
	{
		// Colored-rectangle map: one rectangle per processing tile, fill colour
		// from TileStatus, stroke 30% darker so boundaries stay visible at low
		// zoom. A text count block precedes the map so the FINAL PDF still
		// communicates the run outcome even if a viewer ignores the map page.
		ParameterManager& pm = parameterManager();
		auto layout = pm.layout();
		if (!layout || layout->ncell() == 0) {
			return;
		}

		LazuliLogger& log = LazuliLogger::getLogger();
		const std::vector<TileStatus>& statuses = log.tileStatuses();
		if (statuses.empty()) {
			return;
		}

		int nPending = 0, nProcessing = 0, nComplete = 0, nNoData = 0, nFailed = 0;
		size_t nCounted = 0;
		for (cell_t cell : CellIterator(*layout)) {
			if (!layout->atCellUnsafe(cell).has_value()) continue;
			size_t idx = static_cast<size_t>(cell);
			TileStatus s = idx < statuses.size() ? statuses[idx] : TileStatus::Unknown;
			switch (s) {
			case TileStatus::Pending:    ++nPending; break;
			case TileStatus::Processing: ++nProcessing; break;
			case TileStatus::Complete:   ++nComplete; break;
			case TileStatus::NoData:     ++nNoData; break;
			case TileStatus::Failed:     ++nFailed; break;
			default: break;
			}
			++nCounted;
		}

		// Text counts on a normal page so the run outcome survives even if a
		// PDF viewer trips on the map page below.
		pdf.newPage();
		pdf.writeSubsectionTitle("Final Processing Status");
		std::ostringstream intro;
		intro << "Per-tile completion status at end of run, summed across " << nCounted
		      << " processing tiles.";
		pdf.writeTextBlockWithWrap(intro.str());
		pdf.blankLine();

		auto emit = [&](const char* label, int n) {
			if (n <= 0) return;
			std::ostringstream oss;
			oss << label << ": " << n << " tile" << (n == 1 ? "" : "s");
			pdf.writeTextBlockWithWrap(oss.str());
		};
		emit("Complete", nComplete);
		emit("No Data", nNoData);
		emit("Failed", nFailed);
		emit("Pending (never started)", nPending);
		emit("Processing (run did not finish cleanly)", nProcessing);
		pdf.blankLine();

		// Colored status map.
		double wxmin = layout->xmin();
		double wxmax = layout->xmax();
		double wymin = layout->ymin();
		double wymax = layout->ymax();

		pdf.beginMapPage("Final Processing Status", wxmin, wxmax, wymin, wymax);

		for (cell_t cell : CellIterator(*layout)) {
			if (!layout->atCellUnsafe(cell).has_value()) continue;
			size_t idx = static_cast<size_t>(cell);
			TileStatus s = idx < statuses.size() ? statuses[idx] : TileStatus::Unknown;
			StatusColor c = colorForStatus(s);
			Extent te = layout->extentFromCell(cell);
			pdf.drawMapRect(te.xmin(), te.xmax(), te.ymin(), te.ymax(),
			                c.r * 0.7f, c.g * 0.7f, c.b * 0.7f, 0.2f,
			                true, c.r, c.g, c.b);
		}

		auto legend = [&](TileStatus s, int count, const char* label) {
			if (count <= 0) return;
			StatusColor c = colorForStatus(s);
			std::string text = std::string(label) + " (" + std::to_string(count) + ")";
			pdf.drawMapLegendEntry(text,
			                       c.r * 0.7f, c.g * 0.7f, c.b * 0.7f,
			                       true, c.r, c.g, c.b);
		};
		legend(TileStatus::Complete,   nComplete,   "Complete");
		legend(TileStatus::NoData,     nNoData,     "No Data");
		legend(TileStatus::Failed,     nFailed,     "Failed");
		legend(TileStatus::Pending,    nPending,    "Pending");
		legend(TileStatus::Processing, nProcessing, "Processing");
		pdf.endMapPage();
	}

	void LazuliController::_addRunFailuresSummary(MetadataPdf& pdf) const
	{
		namespace fs = std::filesystem;
		ParameterManager& pm = parameterManager();

		// The previous content ended with _addProjectMapPage, which leaves the
		// current page in path mode with an unbalanced GSave + clip. Text ops on
		// that page would error in libharu and corrupt the doc. Force a fresh
		// page so we start clean in text mode.
		pdf.newPage();
		pdf.writeSubsectionTitle("Run Failures Summary");

		// Read the in-progress processingLog and tally the warning patterns we care
		// about. The log is still open in the LazuliLogger during finalize but the
		// stream is flushed line-by-line so reading from disk is safe.
		fs::path logPath = pm.outFolder() / "processingLog.txt";
		size_t noPointsCount  = 0;   // "No points passed filters in las file ..."
		size_t lazPre14Count  = 0;   // "earlier than version 1.4"
		size_t pdfErrorCount  = 0;   // any "PDF Error:" lines (should be 0)
		size_t crsCheckFailed = 0;   // "Cat8" or "CRS validation" failure lines
		std::string firstNoPointsExample;

		if (fs::exists(logPath)) {
			std::ifstream in(logPath);
			std::string line;
			while (std::getline(in, line)) {
				if (line.find("No points passed filters") != std::string::npos) {
					++noPointsCount;
					if (firstNoPointsExample.empty()) firstNoPointsExample = line;
				} else if (line.find("earlier than version 1.4") != std::string::npos) {
					++lazPre14Count;
				} else if (line.find("PDF Error:") != std::string::npos) {
					++pdfErrorCount;
				} else if (line.find("Cat8") != std::string::npos &&
				           line.find("passed") == std::string::npos) {
					++crsCheckFailed;
				}
			}
		}

		// Tile-status counts from the in-memory tracker.
		LazuliLogger& logger = LazuliLogger::getLogger();
		const std::vector<TileStatus>& statuses = logger.tileStatuses();
		size_t nFailedTiles = 0, nNoDataTiles = 0;
		for (TileStatus s : statuses) {
			if (s == TileStatus::Failed) ++nFailedTiles;
			else if (s == TileStatus::NoData) ++nNoDataTiles;
		}

		// Input files that were damaged, unreadable, or failed
		std::vector<InputFileRecord> problemFiles;
		for (InputFileRecord& record : logger.inputFiles()) {
			if (record.isProblem()) {
				problemFiles.push_back(std::move(record));
			}
		}

		const bool anyFailure = !problemFiles.empty() || (logger.outputFailureCount() > 0) || (noPointsCount > 0) || (nFailedTiles > 0) ||
		                        (nNoDataTiles > 0) || (lazPre14Count > 0) ||
		                        (pdfErrorCount > 0) || (crsCheckFailed > 0);

		if (!anyFailure) {
			pdf.writeTextBlockWithWrap(
				"No failures or warnings of note were detected during this run.");
			pdf.blankLine();
			return;
		}

		pdf.writeTextBlockWithWrap(
			"The counts below are derived from the run's processingLog.txt and the in-memory "
			"tile-status tracker. Investigate any non-zero category before relying on the run "
			"outputs.");
		pdf.blankLine();

		auto emit = [&](const std::string& label, size_t n) {
			if (n == 0) return;
			std::ostringstream oss;
			oss << label << ": " << n;
			pdf.writeTextBlockWithWrap(oss.str());
		};

		emit("Input files not used, or only in part (damaged, unreadable, or failed)", problemFiles.size());
		const size_t maxFilesListed = 20;
		for (size_t i = 0; i < problemFiles.size() && i < maxFilesListed; ++i) {
			pdf.writeTextBlockWithWrap("    " + problemFiles[i].path + ": " + problemFiles[i].message);
		}
		if (problemFiles.size() > maxFilesListed) {
			pdf.writeTextBlockWithWrap("    and more, listed in processingLog.txt");
		}
		emit("Outputs that could not be written", logger.outputFailureCount());
		emit("LAS files with no points passing filters (height-above-ground rejected)",
		     noPointsCount);
		emit("Failed processing tiles", nFailedTiles);
		emit("NoData processing tiles", nNoDataTiles);
		emit("LAZ files older than v1.4 (possibly stale CRS metadata)", lazPre14Count);
		emit("CRS validation failure lines in log", crsCheckFailed);
		emit("Prior PDF Error lines in log (libharu issues, non-fatal if PDF is present)",
		     pdfErrorCount);

		if (noPointsCount > 0 && !firstNoPointsExample.empty()) {
			pdf.blankLine();
			pdf.writeTextBlockWithWrap("First 'no points passed filters' entry from the log:");
			pdf.writeTextBlockWithWrap(firstNoPointsExample);
		}
		pdf.blankLine();
	}

	void LazuliController::_initInputFiles() const
	{
		ParameterManager& pm = parameterManager();
		LasFileParameter& lasParam = pm.getParam<LasFileParameter>();
		const std::vector<std::string>& names = lasParam.lasFileNames();
		const std::vector<Extent>& extents = pm.lasExtents();

		// 1. the files that will be read, in the order of lasExtents()
		std::vector<InputFileRecord> records;
		auto setExtent = [](InputFileRecord& record, const Extent& e) {
			record.hasExtent = true;
			record.xmin = e.xmin();
			record.xmax = e.xmax();
			record.ymin = e.ymin();
			record.ymax = e.ymax();
		};
		for (size_t i = 0; i < extents.size(); ++i) {
			InputFileRecord record;
			record.path = i < names.size() ? names[i] : "";
			setExtent(record, extents[i]);
			records.push_back(std::move(record));
		}

		// 2. the files refused when their headers were read
		for (const RejectedInputFile& rejected : lasParam.rejectedFiles()) {
			InputFileRecord record;
			record.path = rejected.path;
			record.status = rejected.isHeaderRead ? InputFileStatus::Damaged : InputFileStatus::Unreadable;
			record.pointsExpected = rejected.pointsExpected;
			record.message = rejected.reason;
			if (rejected.isHeaderRead) {
				setExtent(record, rejected.extent);
			}
			records.push_back(std::move(record));
		}
		LazuliLogger::getLogger().initInputFiles(std::move(records));
	}

	int LazuliController::_reportOutcome() const
	{
		LazuliLogger& log = LazuliLogger::getLogger();

		// 1. input files
		size_t nProblemFiles = 0;
		for (const InputFileRecord& record : log.inputFiles()) {
			if (record.isProblem()) {
				++nProblemFiles;
				log.logWarning("Input file not used, or only in part: " + record.path + " (" + record.message + ")");
			}
		}

		// 2. tiles
		size_t nFailedTiles = 0;
		for (TileStatus status : log.tileStatuses()) {
			if (status == TileStatus::Failed) {
				++nFailedTiles;
			}
		}

		// 3. the summary line and the exit code
		const size_t nOutputFailures = log.outputFailureCount();
		if (nProblemFiles == 0 && nFailedTiles == 0 && nOutputFailures == 0) {
			return 0;
		}
		log.logError("The run finished with failures: " + std::to_string(nProblemFiles) + " input file(s) not used or only in part, "
			+ std::to_string(nFailedTiles) + " failed tile(s), " + std::to_string(nOutputFailures) + " output problem(s)");
		return 2;
	}

	void LazuliController::_skipInputFile(size_t n, std::vector<bool>& isFinished)
	{
		// Every file must end in finishLasFile or skipLasFile, so that cells it
		// has in common with other files are still finished
		ParameterManager& pm = parameterManager();
		size_t handlerIndex = 0;
		for (ProductHandler* handler : HandlerRegistrar::get()) {
			const size_t thisIndex = handlerIndex++;
			if (!handler->doThisProduct() || isFinished[thisIndex]) {
				continue;
			}
			isFinished[thisIndex] = true;
			try {
				handler->skipLasFile(pm.lasExtents()[n], n);
			}
			catch (const std::bad_alloc&) {
				throw;
			}
			catch (const std::exception& e) {
				LazuliLogger::getLogger().countOutputFailure(handler->name() + ": cells of a skipped file could not be finished ("
					+ e.what() + "); some cells may be missing");
			}
		}
	}

	const void LazuliController::lasThread(size_t n)
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		std::vector<bool> isFinished(HandlerRegistrar::get().size(), false);
		try {
			_readInputFile(n, isFinished);
		}
		catch (const std::bad_alloc&) {
			throw; // ends the run, with a message about memory
		}
		catch (const std::exception& e) {
			// one bad file must not cost the results of all the others
			const std::string fileName = parameterManager().getParam<LasFileParameter>().lasFileNames()[n];
			log.logError("Processing failed for file " + fileName + ": " + e.what() + ". The run continues without the rest of it.");
			log.setInputFileStatus(n, InputFileStatus::Failed, 0, e.what());
			DiagnosticGeopackage::get().updateLasStatus(n, "error", "", -1, -1, e.what());
			_skipInputFile(n, isFinished);
			log.incrementTask("File Failed");
		}
	}

	void LazuliController::_readInputFile(size_t n, std::vector<bool>& isFinished)
	{
		ParameterManager& pm = parameterManager();
		LazuliLogger& log = LazuliLogger::getLogger();

		auto skipFile = [&](InputFileStatus status, uint64_t pointsRead, const std::string& message) {
			log.setInputFileStatus(n, status, pointsRead, message);
			const bool isOutside = status == InputFileStatus::Skipped;
			DiagnosticGeopackage::get().updateLasStatus(n, isOutside ? "skipped" : "error", "", -1, -1, message);
			_skipInputFile(n, isFinished);
			log.incrementTask(isOutside ? "File Outside Area of Interest" : "File Skipped");
		};

		log.setInputFileStatus(n, InputFileStatus::Reading);
		DiagnosticGeopackage::get().updateLasStatus(n, "processing");
		Extent projectedExtent;
		std::string filename;
		std::unique_ptr<DemAlgoApplier> pointGetter;

		if (pm.isRasterMode()) {
			std::unique_ptr<PointSource> src;
			try {
				src = pm.getRasterPointSource(n);
			}
			catch (const InvalidRasterFileException& e) {
				log.logWarning(e.what());
				skipFile(InputFileStatus::Unreadable, 0, e.what());
				return;
			}
			if (!src) {
				skipFile(InputFileStatus::Unreadable, 0, "The file no longer exists");
				return;
			}
			filename = src->filename();
			DiagnosticGeopackage::get().updateLasStatus(n, "processing", filename);
			if (!pm.overlapsAoI(src->extent())) {
				skipFile(InputFileStatus::Skipped, 0, "Outside the area of interest");
				return;
			}
			projectedExtent = QuadExtent(src->extent(), pm.metricAlign()->crs()).outerExtent();
			LAZULI_CHECK_ABORT;
			pointGetter = pm.demAlgorithm(std::move(src));
		}
		else {
			LasReader lr;
			try {
				lr = pm.getLas(n);
			}
			catch (const InvalidLasFileException& e) {
				log.logWarning(e.what());
				skipFile(InputFileStatus::Unreadable, 0, e.what());
				return;
			}
			if (lr.filename().empty()) {
				skipFile(InputFileStatus::Unreadable, 0, "The file no longer exists");
				return;
			}
			DiagnosticGeopackage::get().updateLasStatus(n, "processing", lr.filename());
			if (!pm.overlapsAoI(lr))
			{
				skipFile(InputFileStatus::Skipped, 0, "Outside the area of interest");
				return;
			}
			// 2C check moved to LasFileParameter::prepareForRun() where native LAS CRS is still available
			// (pm.lasExtents()[n].crs() here is the reprojected output CRS, not the native LAS CRS).
			projectedExtent = QuadExtent(lr, pm.metricAlign()->crs()).outerExtent();
			LAZULI_CHECK_ABORT;

			filename = lr.filename();
			pointGetter = pm.demAlgorithm(std::move(lr));
		}

		const size_t nPoints = 100ll * 1024ll * 1024ll / sizeof(LasPoint); //100 mb per thread

		const uint64_t pointsInFile = pointGetter->pointsRemaining();
		uint64_t pointsReadBefore = 0; // points read by the calls of getPoints that worked
		size_t totalPoints = 0;
		while (pointGetter->pointsRemaining()) {
			std::span<LasPoint> view;
			try {
				view = pointGetter->getPoints(nPoints);
			}
			catch (const InvalidLasFileException& e) {
                std::string fullError = std::string(e.what()) + " in file " + filename;
				log.logError(fullError);
				skipFile(InputFileStatus::Damaged, pointsReadBefore, e.what());
				return;
            }
			pointsReadBefore = pointsInFile - pointGetter->pointsRemaining();
			// 13F — per-point Vector AOI filter (no-op for None/Extent types)
			view = pm.filterSpanAoI(view);
			totalPoints += view.size();
			for (ProductHandler* handler : HandlerRegistrar::get()) {
				if (handler->doThisProduct()) {
					handler->handlePoints(view, projectedExtent, n);
				}
            }
		}

		if (totalPoints == 0) {
			log.logWarning("No points passed filters in las file " + filename + ". Perhaps an issue with the ground models or with the units?");
		}
		LAZULI_CHECK_ABORT;

		if (totalPoints == 0) {
			_skipInputFile(n, isFinished);
		}
		else {
			size_t handlerIndex = 0;
			for (ProductHandler* handler : HandlerRegistrar::get()) {
				const size_t thisIndex = handlerIndex++;
				if (handler->doThisProduct()) {
					// marked first: a handler that fails partway has already released
					// some of the file's cells, and must not release them twice
					isFinished[thisIndex] = true;
					handler->finishLasFile(projectedExtent, n);
				}
			}
		}

		// ISSUE-019: skip getDem/cropRaster when no ground model was used (dem-algo=none
		// or raster-input without dem=).
		if (pm.demExists()) {
			std::shared_ptr<Raster<coord_t>> uncroppedDem = pointGetter->getDem();

			if (uncroppedDem) {
				Raster<coord_t> croppedDem = cropRaster(*uncroppedDem, projectedExtent, SnapType::near);
				for (ProductHandler* handler : HandlerRegistrar::get()) {
					if (handler->doThisProduct()) {
						handler->handleDem(croppedDem, n);
					}
				}
			}
		}

		LAZULI_CHECK_ABORT;
		DiagnosticGeopackage::get().updateLasStatus(n, "complete", "", totalPoints, totalPoints > 0 ? totalPoints : 0);
		log.setInputFileStatus(n, totalPoints > 0 ? InputFileStatus::Done : InputFileStatus::NoPoints, pointsReadBefore);
		log.incrementTask("Las File Finished");
	}

	const void LazuliController::tileThread(cell_t tile)
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		try {
			_processTile(tile);
		}
		catch (const std::bad_alloc&) {
			throw; // ends the run, with a message about memory
		}
		catch (const std::exception& e) {
			log.logError("Processing failed for tile " + parameterManager().layoutTileName(tile) + ": " + e.what());
			log.setTileStatus(static_cast<size_t>(tile), TileStatus::Failed);
			DiagnosticGeopackage::get().setTileError(static_cast<size_t>(tile), e.what());
			log.incrementTask("Tile Failed");
		}
	}

	void LazuliController::_processTile(cell_t tile)
	{
		ParameterManager& pm = parameterManager();

		DiagnosticGeopackage::get().setTileProcessing(static_cast<size_t>(tile));

		if (!pm.layout()->atCellUnsafe(tile).has_value()) {
			return;
		}
		LazuliLogger::getLogger().setTileStatus(static_cast<size_t>(tile), TileStatus::Processing);

        CsmHandler* csmhandler = HandlerRegistrar::get().getHandler<CsmHandler>();
		Raster<csm_t> bufferedCsm = csmhandler->getBufferedCsm(tile);

		if (!bufferedCsm.overlaps(*pm.layout())) { //indicates a filler value due to the buffered tile not having any data
			DiagnosticGeopackage::get().setTileNoData(static_cast<size_t>(tile));
			LazuliLogger::getLogger().setTileStatus(static_cast<size_t>(tile), TileStatus::NoData);
			LazuliLogger::getLogger().incrementTask("Tile Finished");
			return;
		}

		try {
			CropView cv{ &bufferedCsm,pm.layout()->extentFromCell(tile),SnapType::out };
			if (!cv.hasAnyValue()) {
				DiagnosticGeopackage::get().setTileNoData(static_cast<size_t>(tile));
				LazuliLogger::getLogger().setTileStatus(static_cast<size_t>(tile), TileStatus::NoData);
				LazuliLogger::getLogger().incrementTask("Tile Finished");
				return;
			}
		}
		catch (const OutsideExtentException&) {
			DiagnosticGeopackage::get().setTileNoData(static_cast<size_t>(tile));
			LazuliLogger::getLogger().setTileStatus(static_cast<size_t>(tile), TileStatus::NoData);
			LazuliLogger::getLogger().incrementTask("Tile Finished");
			return;
		}

		for (ProductHandler* handler : HandlerRegistrar::get()) {
			if (handler->doThisProduct()) {
				handler->handleCsmTile(bufferedCsm, tile);
			}
        }

		DiagnosticGeopackage::get().setTileComplete(static_cast<size_t>(tile));
		LazuliLogger::getLogger().setTileStatus(static_cast<size_t>(tile), TileStatus::Complete);
		LazuliLogger::getLogger().incrementTask("Tile Finished");
	}

	void LazuliController::cleanUp()
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		log.setProgress("Writing processing-tile layout vector");
		writeLayout();
		for (ProductHandler* handler : HandlerRegistrar::get()) {
			if (handler->doThisProduct()) {
				// Some handlers (Topo, Qa, Tao, Flightline) set their own
				// progress text further down in cleanup(); this generic
				// "Finalizing <name>" is just a default so the GUI never sits
				// on a stale message between handlers.
				log.setProgress("Finalizing " + handler->name());
				handler->cleanup();
			}
            LAZULI_CHECK_ABORT;
        }
	}

	void LazuliController::writeLayout() const {
		ParameterManager& pm = parameterManager();

		Raster<bool>& layout = *pm.layout();

		VectorDataset<Polygon> tileLayout{ layout.crs() };
		tileLayout.addStringField("Name", 13);
		tileLayout.addIntegerField("ID");
		tileLayout.addIntegerField("Column");
		tileLayout.addIntegerField("Row");

		coord_t xAdj = layout.xres() / 2;
		coord_t yAdj = layout.yres() / 2;
		for (cell_t cell : CellIterator(layout)) {
			if (!layout.atCell(cell).has_value()) {
				continue;
			}
			coord_t xCenter = layout.xFromCell(cell);
			coord_t yCenter = layout.yFromCell(cell);
			std::vector<CoordXY> outerRing;
			outerRing.reserve(4);
			outerRing.emplace_back(xCenter - xAdj, yCenter + yAdj);
			outerRing.emplace_back(xCenter + xAdj, yCenter + yAdj);
			outerRing.emplace_back(xCenter + xAdj, yCenter - yAdj);
			outerRing.emplace_back(xCenter - xAdj, yCenter - yAdj);
			Polygon rectangle(outerRing);

			tileLayout.addGeometry(rectangle);
			auto feature = tileLayout.back();
			feature.setStringField("Name", pm.layoutTileName(cell));
			feature.setNumericField("ID", cell);
			feature.setNumericField("Column", layout.colFromCell(cell) + 1);
			feature.setNumericField("Row", layout.rowFromCell(cell) + 1);
		}

		fs::path layoutDir = pm.outFolder() / "Layout";
		fs::path filename = layoutDir / "TileLayout.shp";
		fs::create_directories(layoutDir);


		auto tryWriteShapefile = [&](const VectorDataset<Polygon>& polygon, const fs::path& path) {
			try {
				polygon.writeShapefile(path);
			}
			catch (...) {
				LazuliLogger::getLogger().logError("Could not write " + path.string());
			}
			};

		tryWriteShapefile(tileLayout, filename);

		using LayoutPoly = std::shared_ptr<VectorDataset<Polygon>>;
		LayoutPoly las = pm.lasFileLayout();
		if (las) {
            tryWriteShapefile(*las, layoutDir / "LasFileLayout.shp");
		}
		LayoutPoly dem = pm.demFileLayout();
		if (dem) {
            tryWriteShapefile(*dem, layoutDir / "DemFileLayout.shp");
		}

	}

}