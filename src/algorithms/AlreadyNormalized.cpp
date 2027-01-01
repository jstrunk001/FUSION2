#include"algo_pch.hpp"
#include"AlreadyNormalized.hpp"
#include"..\utils\MetadataPdf.hpp"

namespace lazuli {
	std::unique_ptr<DemAlgoApplier> AlreadyNormalized::getApplier(std::unique_ptr<PointSource> src, const CoordRef& outCrs)
	{
		return std::make_unique<AlreadyNormalizedApplier>(std::move(src), outCrs, _minHt, _maxHt, _zScale, _targetZUnits);
	}
	void AlreadyNormalized::describeInPdf(MetadataPdf& pdf)
	{
		pdf.newPage();
		pdf.writePageTitle("Ground Model Algorithm");
		pdf.writeTextBlockWithWrap("The input data in this run had Z values representing height above ground, not "
			"elevation above sea level. Thus, no ground model was needed.");
	}
	AlreadyNormalizedApplier::AlreadyNormalizedApplier(std::unique_ptr<PointSource> src, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale, const LinearUnit& targetZUnits)
		: DemAlgoApplier(std::move(src), outCrs, minHt, maxHt, zScale, targetZUnits)
	{
	}
	AlreadyNormalizedApplier::AlreadyNormalizedApplier(LasReader&& l, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale, const LinearUnit& targetZUnits)
		: DemAlgoApplier(std::move(l), outCrs, minHt, maxHt, zScale, targetZUnits)
	{
	}
	AlreadyNormalizedApplier::AlreadyNormalizedApplier(const Extent& e, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale)
	{
		_zScale = zScale;
	}
	std::shared_ptr<Raster<coord_t>> AlreadyNormalizedApplier::getDem()
	{
		// ISSUE-019: project the placeholder 1x1 zero DEM into _crs (outCrs) so
		// cropRaster(*uncroppedDem, projectedExtent) never throws CRSMismatchException
		// when input CRS differs from --out-crs.
		Extent e;
		if (_source) {
			e = !_crs.isEmpty() ? QuadExtent(_source->extent(), _crs).outerExtent() : _source->extent();
		}
		std::shared_ptr<Raster<coord_t>> out = std::make_shared<Raster<coord_t>>(Alignment(e, 1, 1));
		out->atCell(0).has_value() = true;
		out->atCell(0).value() = 0;
		return out;
	}
	std::span<LasPoint> AlreadyNormalizedApplier::getPoints(size_t n)
	{
		_points = _source->getPoints(n);
		if (!_targetZUnits.isUnknown()) {
			CoordRef targetCrs = _crs;
			targetCrs.setZUnits(_targetZUnits);
			_points.transform(targetCrs);
		}
		else {
			_points.transform(_crs);
		}

		normalizePointVector(_points);

		return std::ranges::views::counted(_points.begin(), _points.size());
	}
	size_t AlreadyNormalizedApplier::pointsRemaining()
	{
		return _source ? _source->nPointsRemaining() : 0;
	}
}