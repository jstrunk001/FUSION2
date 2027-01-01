#pragma once
#ifndef LP_DEMALGORITHM_H
#define LP_DEMALGORITHM_H

#include"algo_pch.hpp"
#include"PointSource.hpp"

namespace lazuli {

	class MetadataPdf;

	class DemAlgoApplier {
	public:

		virtual ~DemAlgoApplier() = default;

		DemAlgoApplier(std::unique_ptr<PointSource> src, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale = 1.0, const LinearUnit& targetZUnits = linearUnitPresets::unknownLinear)
			: _source(std::move(src)), _crs(outCrs), _minHt(minHt), _maxHt(maxHt), _zScale(zScale), _targetZUnits(targetZUnits) {}
		DemAlgoApplier(LasReader&& l, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale = 1.0, const LinearUnit& targetZUnits = linearUnitPresets::unknownLinear)
			: _source(std::make_unique<LasPointSource>(std::move(l))), _crs(outCrs), _minHt(minHt), _maxHt(maxHt), _zScale(zScale), _targetZUnits(targetZUnits) {}
		DemAlgoApplier() = default;

		virtual std::shared_ptr<Raster<coord_t>> getDem() = 0;

		//the span returned by this function will be valid until the next time getPoints is called
		virtual std::span<LasPoint> getPoints(size_t n) = 0;
		virtual size_t pointsRemaining() = 0;

		//this function is split off mostly to aid with testing
		virtual void normalizePointVector(LidarPointVector& points);
		virtual bool normalizePoint(LasPoint& p) = 0;

	protected:

		std::unique_ptr<PointSource> _source;
		CoordRef _crs;
		coord_t _minHt = 0;
		coord_t _maxHt = 300;
		// BF-03: LAS-native Z -> output Z scale factor. Cat 22's "Same as LAS" + foot-output
		// configuration leaves the output CRS Z unit equal to the LAS-native Z unit (e.g.,
		// metre) so vertScaleFactor() can detect it; this field is the runtime application
		// of that detected factor in the LAS-processing path. Defaults to 1.0 so any code
		// path that doesn't set it (tests, the Extent-only AlreadyNormalized ctor) is
		// equivalent to the pre-fix behavior.
		coord_t _zScale = 1.0;
		// ISSUE-017: explicit target output Z unit (when vert-unit is not CUSTOM).
		// When known, VendorRasterApplier converts DEM cells once directly into
		// _targetZUnits instead of converting to _dem->crs().getZUnits() and then
		// multiplying by _zScale (which double-scaled when --out-crs differed).
		LinearUnit _targetZUnits = linearUnitPresets::unknownLinear;
	};
	
	//This class is intended to be a stand-between a PointSource (LAS or raster) and the code which actually uses the points
	//Because different dem algorithms have different needs (e.g., some need to read all points at the start, some can stream them),
	//this class is responsible for handling that
	class DemAlgorithm {
	public:

		virtual ~DemAlgorithm() = default;

		virtual std::unique_ptr<DemAlgoApplier> getApplier(std::unique_ptr<PointSource> src, const CoordRef& outCrs) = 0;
		virtual std::unique_ptr<DemAlgoApplier> getApplier(LasReader&& l, const CoordRef& outCrs) {
			return getApplier(std::make_unique<LasPointSource>(std::move(l)), outCrs);
		}

		virtual void describeInPdf(MetadataPdf& pdf) = 0;

		void setMinMax(coord_t minHt, coord_t maxHt) {
			_minHt = minHt;
			_maxHt = maxHt;
		}

		// BF-03: LAS-native Z -> output Z scale factor (e.g., 1/0.3048 for metre LAS, foot output).
		// Threaded into each Applier by getApplier() and applied in the LAS-processing path.
		void setZScale(coord_t k) {
			_zScale = k;
		}
		void setTargetZUnits(const LinearUnit& u) {
			_targetZUnits = u;
		}

	protected:
		coord_t _minHt = 0;
		coord_t _maxHt = 300;
		coord_t _zScale = 1.0;
		LinearUnit _targetZUnits = linearUnitPresets::unknownLinear;
	};
}

#endif