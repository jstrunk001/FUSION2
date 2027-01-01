#pragma once
#ifndef LP_VENDORRASTER_H
#define LP_VENDORRASTER_H

#include"DemAlgorithm.hpp"
#include"..\utils\MetadataPdf.hpp"
#include"..\utils\LazuliLogger.hpp"
#include<unordered_set>
#include<mutex>

namespace lazuli {

	template<class FILEGETTER>
	class VendorRasterApplier : public DemAlgoApplier {
	public:
		VendorRasterApplier(FILEGETTER* getter, std::unique_ptr<PointSource> src, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale = 1.0, const LinearUnit& targetZUnits = linearUnitPresets::unknownLinear);
		VendorRasterApplier(FILEGETTER* getter, LasReader&& l, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale = 1.0, const LinearUnit& targetZUnits = linearUnitPresets::unknownLinear);

		std::shared_ptr<Raster<coord_t>> getDem() override;

		//the span returned by this function will be valid until the next time getPoints is called
		std::span<LasPoint> getPoints(size_t n) override;
		size_t pointsRemaining() override;

		bool normalizePoint(LasPoint& p) override;

	private:
		FILEGETTER* _getter;
		std::shared_ptr<Raster<coord_t>> _dem;
		LidarPointVector _points;

		void _makeDem(const Extent& e);
	};

	//this class contains the implementation of the simplest dem algorithm: letting someone else do the work for you.
	//specifically, it takes in raster files from some other program as rasters, usually provided by the lidar vendor, and normalizes using those.
	template<class FILEGETTER>
	class VendorRaster : public DemAlgorithm {
	public:
		VendorRaster(FILEGETTER* getter);

		using DemAlgorithm::getApplier;
		std::unique_ptr<DemAlgoApplier> getApplier(std::unique_ptr<PointSource> src, const CoordRef& outCrs) override;

		void describeInPdf(MetadataPdf& pdf) override;

	private:
		FILEGETTER* _getter;
	};

	template<class FILEGETTER>
	inline VendorRaster<FILEGETTER>::VendorRaster(FILEGETTER* getter) : _getter(getter)
	{
	}

	template<class FILEGETTER>
	inline std::unique_ptr<DemAlgoApplier> VendorRaster<FILEGETTER>::getApplier(std::unique_ptr<PointSource> src, const CoordRef& outCrs)
	{
		return std::make_unique<VendorRasterApplier<FILEGETTER>>(_getter, std::move(src), outCrs, _minHt, _maxHt, _zScale, _targetZUnits);
	}

	template<class FILEGETTER>
	inline void VendorRaster<FILEGETTER>::describeInPdf(MetadataPdf& pdf)
	{
		pdf.newPage();
		pdf.writePageTitle("Ground Model Algorithm");

		pdf.writeTextBlockWithWrap("In this run, Lazuli did not calculate its own ground model. "
			"Instead, the user supplied a rasterized ground model produced by previous software. "
			"The elevation of the ground beneath each point was estimated with a bilinear interpolation from those rasters.");
	}

	template<class FILEGETTER>
	inline VendorRasterApplier<FILEGETTER>::VendorRasterApplier(FILEGETTER* getter, std::unique_ptr<PointSource> src, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale, const LinearUnit& targetZUnits)
		: DemAlgoApplier(std::move(src), outCrs, minHt, maxHt, zScale, targetZUnits), _getter(getter)
	{
		if (!_getter) {
			throw std::invalid_argument("Null getter in VendorRasterApplier");
		}

		_makeDem(_source->extent());
	}
	template<class FILEGETTER>
	inline VendorRasterApplier<FILEGETTER>::VendorRasterApplier(FILEGETTER* getter, LasReader&& l, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale, const LinearUnit& targetZUnits)
		: VendorRasterApplier(getter, std::make_unique<LasPointSource>(std::move(l)), outCrs, minHt, maxHt, zScale, targetZUnits)
	{
	}
	template<class FILEGETTER>
	inline std::shared_ptr<Raster<coord_t>> VendorRasterApplier<FILEGETTER>::getDem()
	{
		return _dem;
	}
	template<class FILEGETTER>
	inline std::span<LasPoint> VendorRasterApplier<FILEGETTER>::getPoints(size_t n)
	{
		_points = _source->getPoints(n);
		if (!_targetZUnits.isUnknown()) {
			// ISSUE-017: convert XY to _crs and Z once directly from native Z into
			// _targetZUnits via CoordTransform::transformXYZ (avoiding double-scaling
			// when --out-crs differs from input CRS).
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
	template<class FILEGETTER>
	inline size_t VendorRasterApplier<FILEGETTER>::pointsRemaining()
	{
		return _source ? _source->nPointsRemaining() : 0;
	}
	template<class FILEGETTER>
	inline bool VendorRasterApplier<FILEGETTER>::normalizePoint(LasPoint& p)
	{
		auto v = _dem->extract(p.x, p.y, ExtractMethod::bilinear);
		if (!v.has_value()) {
			return false;
		}
		// When _targetZUnits is set, both p.z (via _points.transform(targetCrs)) and
		// _dem (via _makeDem) are already in _targetZUnits. Only apply _zScale in
		// CUSTOM / legacy mode where _targetZUnits is unknown.
		if (_targetZUnits.isUnknown()) {
			p.z = (p.z * _zScale) - v.value();
		}
		else {
			p.z = p.z - v.value();
		}
		return true;
	}
	template<class FILEGETTER>
	inline void VendorRasterApplier<FILEGETTER>::_makeDem(const Extent& e)
	{

		Extent projE = QuadExtent(e, _crs).outerExtent();

		std::vector<Raster<coord_t>> overlappingDems;

		Alignment finestAlign = *(_getter->demAligns().begin());
		Extent buffer = bufferExtent(projE, std::max(finestAlign.xres(), finestAlign.yres()));
		finestAlign = transformAlignment(finestAlign, projE.crs());

		for (size_t i = 0; i < _getter->nDem(); ++i) {
			Alignment projAlign = _getter->demAlign(i, _crs);
			if (!projAlign.overlaps(buffer)) {
				continue;
			}

			std::optional<Raster<coord_t>> dem = _getter->getDem(i, buffer);
			if (!dem.has_value()) {
				continue;
			}
			if (!dem.value().crs().isConsistentHoriz(projE.crs())) {
				// 2D: warn once per DEM index per run when a CRS mismatch triggers reprojection.
				// Dedup state is static because _makeDem is called once per LAS thread per DEM overlap;
				// without dedup we emit (nLas x nDem) copies of the same warning. Cross-run carryover
				// (same process, second run) is a known limitation — acceptable since CLI mode is
				// per-process and GUI reruns are rare.
				static std::mutex warnedMut;
				static std::unordered_set<size_t> warnedDemIdx;
				bool shouldWarn;
				{
					std::lock_guard<std::mutex> lk(warnedMut);
					shouldWarn = warnedDemIdx.insert(i).second;
				}
				if (shouldWarn) {
					auto xyUnit = [](const CoordRef& c) -> std::string {
						auto u = c.getXYLinearUnits();
						return u.has_value() ? u->name() : std::string("unknown");
					};
					LazuliLogger::getLogger().logWarning(
						"Cat2D: DEM " + std::to_string(i) + " CRS (EPSG:" + dem.value().crs().getEPSG() +
						", " + xyUnit(dem.value().crs()) + ") differs from output CRS (EPSG:" +
						projE.crs().getEPSG() + ", " + xyUnit(projE.crs()) + "); reprojecting.");
				}
				// ISSUE-017: transformRaster replaces the raster's CRS with projE.crs()
				// (horizontal + Z metadata) without converting cell elevation values.
				// Preserve the DEM's original Z unit so the conversion below still runs.
				LinearUnit origDemZUnits = dem.value().crs().getZUnits();
				dem = transformRaster(dem.value(), projE.crs(), ExtractMethod::bilinear);
				if (!origDemZUnits.isUnknown()) {
					dem.value().setZUnits(origDemZUnits);
				}
			}
			overlappingDems.emplace_back(std::move(dem.value()));
		}

		Alignment outAlign = extendAlignment(finestAlign, projE, SnapType::out);
		outAlign = cropAlignment(outAlign, projE, SnapType::out);

		Alignment bufferedAlign = extendAlignment(outAlign, buffer, SnapType::out);

		_dem = std::make_shared<Raster<coord_t>>(bufferedAlign);

		for (Raster<coord_t>& dem : overlappingDems) {
			if (dem.ncell() == 0) {
				continue;
			}
			if (!_targetZUnits.isUnknown()) {
				// ISSUE-017: convert DEM elevation values once directly from their
				// native unit into the target output vertical unit (matching p.z * _zScale).
				if (!dem.crs().getZUnits().isUnknown() && !dem.crs().getZUnits().isConsistent(_targetZUnits)) {
					LinearUnitConverter converter{ dem.crs().getZUnits(), _targetZUnits };
					converter.convertManyInPlace(&dem[0].value(), dem.ncell(), sizeof(coord_t));
				}
			}
			else {
				if (!dem.crs().isConsistentZUnits(_dem->crs())) {
					LinearUnitConverter converter{ dem.crs().getZUnits(),_dem->crs().getZUnits() };
					converter.convertManyInPlace(&dem[0].value(), dem.ncell(), sizeof(coord_t));
				}
				if (_zScale != 1.0) {
					for (cell_t i = 0; i < dem.ncell(); ++i) {
						if (dem[i].has_value()) {
							dem[i].value() *= _zScale;
						}
					}
				}
			}
			Raster<coord_t> resampled;
			if (!_dem->consistentAlignment(dem)) {
				resampled = resampleRaster(dem, *_dem, ExtractMethod::bilinear);
			}
			const Raster<coord_t>* useRaster = _dem->consistentAlignment(dem) ? &dem : &resampled;

			_dem->overlay(*useRaster, [](coord_t a, coord_t b) {return a; });
		}
	}
}

#endif