#pragma once
#ifndef LP_LAZULICONTROLLER_H
#define LP_LAZULICONTROLLER_H

#include"..\utils\lazulilogger.hpp"
#include"..\utils\MetadataPdf.hpp"
#include"ProductHandler.hpp"

#include<memory>

namespace lazuli {

	class LazuliController {
	public:

		LazuliController();

		bool processFullArea();

		bool isRunning() const;

		void sendAbortSignal();

	protected:
		mutable std::atomic_bool _isRunning = false;

		const void lasThread(size_t n);
		const void tileThread(cell_t tile);
		void cleanUp();

		void writeLayout() const;
		void writeParams() const;
		// Builds the metadata PDF up through the project map page and saves a copy to disk.
		// Acts as a crash-safety partial — if Lazuli crashes mid-run, this PDF still exists.
		// finalizeMetadata() emits a second PDF with a _final suffix that includes the
		// final-status map page; both files coexist.
		void buildMetadata() const;
		// Builds a fresh metadata PDF from scratch (the libharu doc cannot be drawn into
		// after HPDF_SaveToFile), appends a run-failures-summary section + the
		// per-tile final-status map page, and saves it to a new path with the
		// _FINAL suffix. No-op if buildMetadata() was not called.
		void finalizeMetadata() const;

	private:

		bool _needAbort = false;

		mutable std::filesystem::path _metadataPdfPath;
		mutable std::filesystem::path _metadataPdfFinalPath;

		// Fills `pdf` with everything except the final-status map page: splash, INI
		// descriptions, parameter descriptions, per-handler describeInPdf, CRS inventory,
		// vertical-units diagnostic, project map page. Used by both buildMetadata() (for
		// the partial save) and finalizeMetadata() (for the _final save).
		void _writeMetadataContent(MetadataPdf& pdf) const;
		void _addProjectMapPage(MetadataPdf& pdf) const;
		void _addFinalStatusMapPage(MetadataPdf& pdf) const;
		// Reads the run's processingLog.txt and emits a summary of warnings and
		// failures (LAS files with no points passing filters, failed/NoData tiles,
		// LAZ < v1.4 advisories, any prior PDF errors). Only meaningful in the
		// FINAL PDF (called from finalizeMetadata after all processing is done).
		void _addRunFailuresSummary(MetadataPdf& pdf) const;

		template<typename WORKERFUNC>
		void _distributeWork(uint64_t& sofar, uint64_t max, const WORKERFUNC& func, std::mutex& mut) {
			while (true) {
				cell_t thisidx;
				{
					std::lock_guard lock(mut);
					if (sofar >= max) {
						break;
					}
					thisidx = sofar;
					++sofar;
				}
#if LAZULI_HANDLE_ERRORS
				try {
#endif
					func(thisidx);
#if LAZULI_HANDLE_ERRORS
				}
				catch (const std::exception& e) {
					LazuliLogger& log = LazuliLogger::getLogger();
					log.logError("Fatal error: " + std::string(e.what()));
					log.logMessage("Please report this bug at https://github.com/jstrunk001/lazuli/issues");
					_needAbort = true;
					return;
				}
#endif
			}
		}
	};
}

#endif