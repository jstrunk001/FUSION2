#include"algo_pch.hpp"
#include"PointSource.hpp"

#include<gdal_priv.h>
#include<algorithm>
#include<cmath>

namespace lazuli {

	// -----------------------------------------------------------------------
	// LasPointSource
	// -----------------------------------------------------------------------

	LasPointSource::LasPointSource(LasReader&& reader)
		: _las(std::move(reader)), _filename(_las.filename())
	{
	}

	const Extent& LasPointSource::extent() const
	{
		return _las;
	}

	std::string LasPointSource::filename() const
	{
		return _filename;
	}

	size_t LasPointSource::nPointsRemaining()
	{
		return _las.nPointsRemaining();
	}

	LidarPointVector LasPointSource::getPoints(size_t n)
	{
		return _las.getPoints(n);
	}

	// -----------------------------------------------------------------------
	// RasterPointSource
	// -----------------------------------------------------------------------

	RasterPointSource::RasterPointSource(const std::string& file,
		const CoordRef& crsOverride,
		const LinearUnit& zUnitOverride)
		: _filename(file), _align(file)
	{
		// 1. Apply any user CRS or vertical-unit override to the raster alignment.
		if (!crsOverride.isEmpty()) {
			_align.defineCRS(crsOverride);
		}
		if (!zUnitOverride.isUnknown()) {
			_align.setZUnits(zUnitOverride);
		}
		else if (_align.crs().getZUnits().isUnknown()) {
			auto xyUnits = _align.crs().getXYLinearUnits();
			if (xyUnits.has_value() && !xyUnits->isUnknown()) {
				_align.setZUnits(xyUnits.value());
			}
		}

		// 2. Open the raster with GDAL for row-block streaming.
		GDALAllRegister();
		_dataset = static_cast<GDALDataset*>(GDALOpen(file.c_str(), GA_ReadOnly));
		if (!_dataset) {
			throw InvalidRasterFileException("Unable to open raster file: " + file);
		}

		if (_dataset->GetGeoTransform(_gt) != CE_None) {
			GDALClose(_dataset);
			_dataset = nullptr;
			throw InvalidRasterFileException("Raster has no geotransform: " + file);
		}

		_nCols = _dataset->GetRasterXSize();
		_nRows = _dataset->GetRasterYSize();

		GDALRasterBand* band = _dataset->GetRasterBand(1);
		if (!band) {
			GDALClose(_dataset);
			_dataset = nullptr;
			throw InvalidRasterFileException("Raster has no band 1: " + file);
		}
		_noDataVal = band->GetNoDataValue(&_hasNoData);
	}

	RasterPointSource::~RasterPointSource()
	{
		if (_dataset) {
			GDALClose(_dataset);
			_dataset = nullptr;
		}
	}

	const Extent& RasterPointSource::extent() const
	{
		return _align;
	}

	std::string RasterPointSource::filename() const
	{
		return _filename;
	}

	size_t RasterPointSource::nPointsRemaining()
	{
		if (!_dataset || _curRow >= _nRows || _nCols <= 0) {
			return 0;
		}
		size_t remainingRows = static_cast<size_t>(_nRows - _curRow);
		size_t totalRemaining = remainingRows * static_cast<size_t>(_nCols) - static_cast<size_t>(_curCol);
		return totalRemaining;
	}

	bool RasterPointSource::_isNoData(double value) const
	{
		if (!std::isfinite(value)) {
			return true;
		}
		if (!_hasNoData) {
			return false;
		}
		if (value == _noDataVal) {
			return true;
		}
		// Handle float32 NoData values that may differ slightly after promotion to double.
		if (std::abs(_noDataVal) > 1e6) {
			return std::abs(value - _noDataVal) <= 1e-6 * std::abs(_noDataVal);
		}
		return false;
	}

	bool RasterPointSource::_loadNextBlock()
	{
		if (!_dataset || _curRow >= _nRows) {
			return false;
		}
		_blockStartRow = _curRow;
		_blockRows = std::min(_blockHeight, _nRows - _blockStartRow);
		_block.resize(static_cast<size_t>(_blockRows) * static_cast<size_t>(_nCols));

		GDALRasterBand* band = _dataset->GetRasterBand(1);
		CPLErr err = band->RasterIO(
			GF_Read,
			0, _blockStartRow,
			_nCols, _blockRows,
			_block.data(),
			_nCols, _blockRows,
			GDT_Float64,
			0, 0);
		if (err != CE_None) {
			_curRow = _nRows;
			_curCol = 0;
			return false;
		}
		return true;
	}

	LidarPointVector RasterPointSource::getPoints(size_t n)
	{
		LidarPointVector out(_align.crs());
		if (n == 0 || nPointsRemaining() == 0) {
			return out;
		}

		// 1. Reserve a reasonable chunk without over-allocating for huge n.
		size_t toReserve = std::min<size_t>({ n, nPointsRemaining(), static_cast<size_t>(1024 * 1024) });
		out.reserve(toReserve);

		// 2. Stream pixels row-by-row from 512-row GDAL blocks.
		while (out.size() < n && _curRow < _nRows) {
			if (_blockRows == 0 || _curRow < _blockStartRow || _curRow >= _blockStartRow + _blockRows) {
				if (!_loadNextBlock()) {
					break;
				}
			}

			int localRow = _curRow - _blockStartRow;
			const double* rowPtr = _block.data() + static_cast<size_t>(localRow) * static_cast<size_t>(_nCols);
			double rowCenter = static_cast<double>(_curRow) + 0.5;

			for (; _curCol < _nCols && out.size() < n; ++_curCol) {
				double val = rowPtr[_curCol];
				if (_isNoData(val)) {
					continue;
				}

				double colCenter = static_cast<double>(_curCol) + 0.5;
				coord_t x = static_cast<coord_t>(_gt[0] + colCenter * _gt[1] + rowCenter * _gt[2]);
				coord_t y = static_cast<coord_t>(_gt[3] + colCenter * _gt[4] + rowCenter * _gt[5]);
				coord_t z = static_cast<coord_t>(val);
				out.emplace_back(x, y, z, 0, static_cast<uint8_t>(1));
			}

			if (_curCol >= _nCols) {
				_curCol = 0;
				++_curRow;
			}
		}

		return out;
	}

}

