#pragma once
#ifndef LP_BANDMETRICPARAMETER_H
#define LP_BANDMETRICPARAMETER_H

#include"Parameter.hpp"

namespace lazuli {
	class BandMetricParameter : public Parameter {
	public:

		BandMetricParameter();
		LAZULI_PARAMETER_REGISTER_DECLARE;

		void addToCmd(BoostOptDesc& visible,
			BoostOptDesc& hidden) override;

		std::ostream& printToIni(std::ostream& o) override;

		ParamCategory getCategory() const override;

		void renderGui() override;

		void importFromBoost() override;
		void updateUnits() override;

		bool prepareForRun() override;
		void cleanAfterRun() override;

		void reset() override;

		bool doIntensityMetrics() const;
		bool doSpectralMetrics() const;

	private:
		CheckBox _doIntensity{ "Intensity Point Metrics", "intensity-metrics",
			"Calculate a suite of quantile metrics from canopy return intensity values." };
		CheckBox _doSpectral{ "Spectral Point Metrics", "spectral-metrics",
			"Calculate a suite of quantile metrics from canopy return spectral values (R/G/B/NIR).\n"
			"Requires input LAS files in point formats 2, 3, 5, 7, 8, or 10." };
	};
}

#endif
