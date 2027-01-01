#include"run_pch.hpp"
#include"FileCellAccumulator.hpp"

namespace lazuli {

	FileCellAccumulator::FileCellAccumulator(size_t nCells, size_t batchSize)
		: _nCells(nCells), _batchSize(batchSize)
	{
		if (nCells >= std::numeric_limits<uint32_t>::max() || batchSize == 0 || batchSize >= std::numeric_limits<uint32_t>::max()) {
			throw std::invalid_argument("FileCellAccumulator: cell count or batch size out of range");
		}
		const PointMetricCalculator::Settings& settings = PointMetricCalculator::settings();
		_keepHeights = settings.doHtGroup || settings.doCoverGroup;
		_keepIntensities = settings.doIntensityGroup;
		_counts.resize(nCells);
		if (settings.doStrataGroup) {
			_nStrata = settings.strataBreaks.size() + 1;
			_strata.resize(nCells * _nStrata);
			if (settings.doIntensityStrata) {
				_intensityStrata.resize(nCells * _nStrata);
			}
		}

		// reserving the whole buffer now means it never moves while it fills;
		// Windows supplies the memory only as it is written to
		if (_keepHeights || _keepIntensities) {
			_bufferCells.reserve(batchSize);
		}
		if (_keepHeights) {
			_bufferHeights.reserve(batchSize);
		}
		if (_keepIntensities) {
			_bufferIntensities.reserve(batchSize);
		}
	}

	void FileCellAccumulator::_storeBatch()
	{
		const size_t nRecords = _bufferCells.size();
		if (nRecords == 0) {
			return;
		}
		Batch batch;

		// 1. count each cell's records, then turn the counts into start positions
		batch.cellStart.assign(_nCells + 1, 0);
		for (uint32_t cell : _bufferCells) {
			batch.cellStart[cell + 1]++;
		}
		for (size_t c = 0; c < _nCells; ++c) {
			batch.cellStart[c + 1] += batch.cellStart[c];
		}

		// 2. copy each value to the next free position of its cell
		std::vector<uint32_t> nextPosition(batch.cellStart.begin(), batch.cellStart.end() - 1);
		if (_keepHeights) {
			batch.heights = std::make_unique_for_overwrite<float[]>(nRecords);
		}
		if (_keepIntensities) {
			batch.intensities = std::make_unique_for_overwrite<uint16_t[]>(nRecords);
		}
		for (size_t i = 0; i < nRecords; ++i) {
			uint32_t position = nextPosition[_bufferCells[i]]++;
			if (_keepHeights) {
				batch.heights[position] = _bufferHeights[i];
			}
			if (_keepIntensities) {
				batch.intensities[position] = _bufferIntensities[i];
			}
		}
		_batches.push_back(std::move(batch));

		// 3. empty the buffer, keeping its memory for the next batch
		_bufferCells.clear();
		_bufferHeights.clear();
		_bufferIntensities.clear();
	}

	void FileCellAccumulator::finishAdding()
	{
		_storeBatch();
		std::vector<uint32_t>().swap(_bufferCells);
		std::vector<float>().swap(_bufferHeights);
		std::vector<uint16_t>().swap(_bufferIntensities);
	}

	CellCounts FileCellAccumulator::_cellCounts(size_t cell) const
	{
		const Counts& from = _counts[cell];
		CellCounts counts;
		counts.totalReturns = from.total;
		counts.firstReturns = from.first;
		counts.canopyReturns = from.canopy;
		for (size_t i = 0; i < counts.returnNumberCounts.size(); ++i) {
			counts.returnNumberCounts[i] = from.byReturnNumber[i];
		}
		return counts;
	}

	void FileCellAccumulator::_appendBatch(const Batch& batch, size_t cell, std::vector<float>* heights, std::vector<uint16_t>* intensities)
	{
		const uint32_t start = batch.cellStart[cell];
		const uint32_t end = batch.cellStart[cell + 1];
		if (start == end) {
			return;
		}
		if (batch.heights) {
			heights->insert(heights->end(), batch.heights.get() + start, batch.heights.get() + end);
		}
		if (batch.intensities) {
			intensities->insert(intensities->end(), batch.intensities.get() + start, batch.intensities.get() + end);
		}
	}

	void FileCellAccumulator::computeResults(size_t cell, PointMetricCalculator::Results& out) const
	{
		// work arrays, reused from cell to cell
		thread_local std::vector<float> heights;
		thread_local std::vector<uint16_t> intensities;
		heights.clear();
		intensities.clear();
		for (const Batch& batch : _batches) {
			_appendBatch(batch, cell, &heights, &intensities);
		}
		const RunningStats* strata = _strata.empty() ? nullptr : &_strata[cell * _nStrata];
		const RunningStats* intensityStrata = _intensityStrata.empty() ? nullptr : &_intensityStrata[cell * _nStrata];
		PointMetricCalculator::computeResults(_cellCounts(cell), heights, intensities, strata, intensityStrata, out);
	}

	PointMetricCalculator FileCellAccumulator::_startExtract(size_t cell) const
	{
		PointMetricCalculator calculator;
		if (!hasPoints(cell)) {
			return calculator;
		}
		PointMetricCalculator::CellData& d = calculator._ensureData();
		d.counts = _cellCounts(cell);
		if (_keepHeights && d.counts.canopyReturns > 0) {
			d.heightParts.emplace_back().reserve((size_t)d.counts.canopyReturns);
		}
		if (_keepIntensities && d.counts.canopyReturns > 0) {
			d.intensityParts.emplace_back().reserve((size_t)d.counts.canopyReturns);
		}
		if (!_strata.empty()) {
			auto first = _strata.begin() + cell * _nStrata;
			d.strata.assign(first, first + _nStrata);
		}
		if (!_intensityStrata.empty()) {
			auto first = _intensityStrata.begin() + cell * _nStrata;
			d.intensityStrata.assign(first, first + _nStrata);
		}
		return calculator;
	}

	PointMetricCalculator FileCellAccumulator::extractCell(size_t cell) const
	{
		PointMetricCalculator calculator = _startExtract(cell);
		if (_counts[cell].canopy > 0) {
			PointMetricCalculator::CellData& d = *calculator._data;
			for (const Batch& batch : _batches) {
				_appendBatch(batch, cell, _keepHeights ? &d.heightParts[0] : nullptr, _keepIntensities ? &d.intensityParts[0] : nullptr);
			}
		}
		return calculator;
	}

	std::vector<PointMetricCalculator> FileCellAccumulator::extractCellsAndRelease(const std::vector<size_t>& cells)
	{
		// 1. counts, strata, and empty arrays of the right size for every cell
		std::vector<PointMetricCalculator> calculators;
		calculators.reserve(cells.size());
		for (size_t cell : cells) {
			calculators.push_back(_startExtract(cell));
		}

		// 2. copy one batch at a time, freeing each before the next is copied
		for (Batch& batch : _batches) {
			for (size_t i = 0; i < cells.size(); ++i) {
				if (_counts[cells[i]].canopy == 0) {
					continue;
				}
				PointMetricCalculator::CellData& d = *calculators[i]._data;
				_appendBatch(batch, cells[i], _keepHeights ? &d.heightParts[0] : nullptr, _keepIntensities ? &d.intensityParts[0] : nullptr);
			}
			batch = Batch();
		}
		_batches.clear();
		return calculators;
	}
}
