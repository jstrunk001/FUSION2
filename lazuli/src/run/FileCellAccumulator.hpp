#pragma once
#ifndef lp_filecellaccumulator_h
#define lp_filecellaccumulator_h

#include"run_pch.hpp"
#include"PointMetricCalculator.hpp"

namespace lazuli {

	// Collects the returns of one point file for every metric cell the file
	// covers, using a few large arrays instead of one growing list per cell.
	//
	// Counts are kept in one array indexed by cell. Canopy heights (and
	// intensities) go into a buffer of (cell, value) records. When the buffer
	// is full its values are grouped by cell and stored as a batch, which needs
	// only the values and one start position per cell. A cell's values are the
	// pieces it has in each batch, read together when the cell is computed.
	//
	// Used by one thread at a time. Cells are numbered from 0 within the file.
	class FileCellAccumulator {
	public:
		// 8 million records: a 64 MB buffer of cell numbers and heights
		static constexpr size_t defaultBatchSize = 8ull * 1024ull * 1024ull;

		explicit FileCellAccumulator(size_t nCells, size_t batchSize = defaultBatchSize);

		// Adds one return to a cell
		inline void addPoint(size_t cell, const LasPoint& lp) {
			const PointMetricCalculator::Settings& settings = PointMetricCalculator::settings();
			const double height = lp.z;
			Counts& counts = _counts[cell];

			// 1. counts of all returns and of each return number
			counts.total++;
			if (lp.returnNumber == 1) {
				counts.first++;
			}
			counts.byReturnNumber[PointMetricCalculator::returnNumberIndex(lp.returnNumber)]++;

			// 2. strata, which include every return
			if (_nStrata > 0) {
				size_t statsIdx = cell * _nStrata + fusionstats::assignStratumIndex(height, settings.strataBreaks);
				_strata[statsIdx].add((float)height);
				if (settings.doIntensityStrata) {
					_intensityStrata[statsIdx].add((float)lp.intensity);
				}
			}

			// 3. heights and intensities of returns at or above the canopy cutoff
			if (height >= settings.canopyCutoff) {
				counts.canopy++;
				if (_keepHeights || _keepIntensities) {
					_bufferCells.push_back((uint32_t)cell);
					if (_keepHeights) {
						_bufferHeights.push_back(fusionstats::roundHeight(height, settings.roundingMultiplier));
					}
					if (_keepIntensities) {
						_bufferIntensities.push_back((uint16_t)lp.intensity);
					}
					if (_bufferCells.size() == _batchSize) {
						_storeBatch();
					}
				}
			}
		}

		// Call once after the last return, before reading any cell. Groups what
		// is left in the buffer and frees the buffer.
		void finishAdding();

		bool hasPoints(size_t cell) const { return _counts[cell].total > 0; }

		// Computes the bands of a cell that only this file has returns in.
		// Call only when hasPoints(cell) is true.
		void computeResults(size_t cell, PointMetricCalculator::Results& out) const;

		// This file's returns in one cell, copied into arrays of the exact size
		PointMetricCalculator extractCell(size_t cell) const;

		// The same for many cells, for use as the last step: each batch is freed
		// as soon as it has been copied, so the copies take the place of the
		// batches in memory. No heights can be read from this object afterward.
		std::vector<PointMetricCalculator> extractCellsAndRelease(const std::vector<size_t>& cells);

		size_t nBatches() const { return _batches.size(); }

	private:
		// 32-bit counts are enough for the returns of one file in one cell
		struct Counts {
			uint32_t total = 0;
			uint32_t first = 0;
			uint32_t canopy = 0;
			std::array<uint32_t, 9> byReturnNumber{};
		};

		// Values grouped by cell: cell c holds positions cellStart[c] up to
		// cellStart[c + 1]
		struct Batch {
			std::vector<uint32_t> cellStart;
			std::unique_ptr<float[]> heights;
			std::unique_ptr<uint16_t[]> intensities;
		};

		size_t _nCells;
		size_t _batchSize;
		size_t _nStrata = 0;
		bool _keepHeights = false;
		bool _keepIntensities = false;

		std::vector<Counts> _counts;
		std::vector<RunningStats> _strata;          // _nStrata per cell
		std::vector<RunningStats> _intensityStrata; // _nStrata per cell

		std::vector<uint32_t> _bufferCells;
		std::vector<float> _bufferHeights;
		std::vector<uint16_t> _bufferIntensities;
		std::vector<Batch> _batches;

		void _storeBatch();
		CellCounts _cellCounts(size_t cell) const;

		// A calculator with this file's counts and strata for a cell, and empty
		// height and intensity arrays with room for the exact number of values
		PointMetricCalculator _startExtract(size_t cell) const;
		static void _appendBatch(const Batch& batch, size_t cell, std::vector<float>* heights, std::vector<uint16_t>* intensities);
	};
}

#endif
