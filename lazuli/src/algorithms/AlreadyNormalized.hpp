#pragma once
#ifndef LP_ALREADYNORMALIZED_H
#define LP_ALREADYNORMALIZED_H

#include"DemAlgorithm.hpp"

namespace lazuli {

	class AlreadyNormalizedApplier : public DemAlgoApplier {
	public:

		AlreadyNormalizedApplier(std::unique_ptr<PointSource> src, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale = 1.0, const LinearUnit& targetZUnits = linearUnitPresets::unknownLinear);
		AlreadyNormalizedApplier(LasReader&& l, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale = 1.0, const LinearUnit& targetZUnits = linearUnitPresets::unknownLinear);
		AlreadyNormalizedApplier(const Extent& e, const CoordRef& outCrs, coord_t minHt, coord_t maxHt, coord_t zScale = 1.0);

		std::shared_ptr<Raster<coord_t>> getDem() override;
		std::span<LasPoint> getPoints(size_t n) override;
		size_t pointsRemaining() override;

		bool normalizePoint(LasPoint& p) override;


	private:
		LidarPointVector _points;
	};

	//The most basic possible algorithm: none. The input data is already normalized to the ground
	class AlreadyNormalized : public DemAlgorithm {
	public:

		using DemAlgorithm::getApplier;
		std::unique_ptr<DemAlgoApplier> getApplier(std::unique_ptr<PointSource> src, const CoordRef& outCrs) override;

		void describeInPdf(MetadataPdf& pdf) override;
	};

	inline bool lazuli::AlreadyNormalizedApplier::normalizePoint(LasPoint& p)
	{
		// When _targetZUnits is set, _points.transform(targetCrs) in getPoints()
		// already converted p.z once directly into _targetZUnits; only apply
		// _zScale in CUSTOM / legacy mode where _targetZUnits is unknown.
		if (_targetZUnits.isUnknown()) {
			p.z *= _zScale;
		}
		return true;
	}
}

#endif