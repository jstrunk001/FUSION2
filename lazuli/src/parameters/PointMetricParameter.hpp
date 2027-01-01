#pragma once
#ifndef LP_POINTMETRICPARAMETER_H
#define LP_POINTMETRICPARAMETER_H

#include"Parameter.hpp"

namespace lazuli {
	class PointMetricParameter : public Parameter {
	public:

		PointMetricParameter();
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

		bool doAllReturns() const;
		bool doFirstReturns() const;

		const std::vector<coord_t>& strata() const;
		const std::vector<std::string>& strataNames();
		coord_t canopyCutoff() const;
		bool doStratumMetrics() const;
		bool doAdvancedPointMetrics() const;
		bool doHeightMetrics() const;
		bool doCoverMetrics() const;
		bool doIntensityMetrics() const;
		bool doExactHeights() const;
		bool doLegacyMetricFiles() const;

	private:
		Title _title{ "Point Metric Options" };

		NumericTextBoxWithUnits _canopyCutoff{ "Canopy Cutoff:","canopy",2,
		"The height threshold for a point to be considered canopy." };
		MultiNumericTextBoxWithUnits _strata{ "Stratum Breaks:","strata","0.5,1,2,4,8,16,32,48,64",
			"A comma-separated list of strata breaks on which to calculate strata metrics." };
		RadioBoolean _advMetrics{ "adv-point","All Metrics","Common Metrics",
		"Calculate a larger suite of point metrics." };
		InvertedCheckBox _doHeightMetrics{ "Height Metrics","skip-height-metrics",
			"Calculate quantile and summary statistics on canopy point heights." };
		InvertedCheckBox _doStrata{ "Calculate Strata Metrics","skip-strata" };
		InvertedCheckBox _doCoverMetrics{ "Cover Metrics","skip-cover-metrics",
			"Calculate canopy cover, point density, and return-number counts." };
		InvertedCheckBox _doIntensityMetrics{ "Intensity Metrics","skip-intensity-metrics",
			"Calculate statistics of the intensity of canopy returns (int_* bands)." };
		CheckBox _exactHeights{ "Exact Heights","exact-heights",
			"Compute height metrics from exact heights. By default each height is rounded to the middle "
			"of its 2 cm (or 1/16 ft) step, as FUSION2 gridmetrics does unless /zexact is given." };
		CheckBox _legacyMetricFiles{ "Also Write Old Metric Files","legacy-metric-files",
			"Also write one file per metric under the names used before the FUSION2 metric names "
			"(for example HeightMetrics/AllReturns/Height_P95_Meters.tif), for scripts that read them." };

		static constexpr int FIRST_RETURNS = RadioDoubleBoolean::FIRST;
		static constexpr int ALL_RETURNS = RadioDoubleBoolean::SECOND;
		static constexpr bool DO_SKIP = true;
		static constexpr bool DONT_SKIP = false;
		RadioDoubleBoolean _whichReturns{ "skip-first-returns","skip-all-returns" };

		std::vector<std::string> _strataNames;

		bool _runPrepared = false;
	};
}

#endif