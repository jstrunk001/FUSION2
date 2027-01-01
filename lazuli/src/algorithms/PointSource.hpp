#pragma once
#ifndef LP_POINTSOURCE_H
#define LP_POINTSOURCE_H

#include"algo_pch.hpp"

class GDALDataset;

namespace lazuli {

	// Common streaming interface for a point cloud source (either a LAS/LAZ file
	// via LasPointSource, or a surface/canopy raster via RasterPointSource).
	// DemAlgoApplier consumes this interface so ground normalization, CRS
	// reprojection, height filtering, and all downstream handlers work the same
	// way on both LAS files and raster tiles.
	class PointSource {
	public:
		virtual ~PointSource() = default;

		virtual const Extent& extent() const = 0;
		virtual std::string filename() const = 0;
		virtual size_t nPointsRemaining() = 0;
		virtual LidarPointVector getPoints(size_t n) = 0;
	};

	// PointSource backed by a LasReader.
	class LasPointSource : public PointSource {
	public:
		explicit LasPointSource(LasReader&& reader);

		const Extent& extent() const override;
		std::string filename() const override;
		size_t nPointsRemaining() override;
		LidarPointVector getPoints(size_t n) override;

	private:
		LasReader _las;
		std::string _filename;
	};

	// PointSource backed by a single-band GDAL raster (e.g. a canopy height model
	// or a surface model). Each non-NoData, finite pixel is emitted as one first
	// return at the pixel center with z equal to the pixel value, intensity 0,
	// and returnNumber 1. Rows are read in blocks so large rasters are never held
	// in memory whole.
	class RasterPointSource : public PointSource {
	public:
		RasterPointSource(const std::string& file,
			const CoordRef& crsOverride = CoordRef(),
			const LinearUnit& zUnitOverride = linearUnitPresets::unknownLinear);
		~RasterPointSource() override;

		RasterPointSource(const RasterPointSource&) = delete;
		RasterPointSource& operator=(const RasterPointSource&) = delete;

		const Extent& extent() const override;
		std::string filename() const override;
		size_t nPointsRemaining() override;
		LidarPointVector getPoints(size_t n) override;

	private:
		bool _loadNextBlock();
		bool _isNoData(double value) const;

		std::string _filename;
		Alignment _align;
		GDALDataset* _dataset = nullptr;

		double _gt[6] = { 0., 1., 0., 0., 0., -1. };
		int _nRows = 0;
		int _nCols = 0;
		int _hasNoData = 0;
		double _noDataVal = 0.0;

		static constexpr int _blockHeight = 512;
		std::vector<double> _block;
		int _blockStartRow = 0;
		int _blockRows = 0;
		int _curRow = 0;
		int _curCol = 0;
	};

}

#endif

