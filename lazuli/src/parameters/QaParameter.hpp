#pragma once
#ifndef LP_QAPARAMETER_H
#define LP_QAPARAMETER_H

#include"Parameter.hpp"

namespace lazuli {

	// Cat 33: Acquisition QA Report parameters.
	// Drives the QaHandler, which emits three QA rasters (10 m pulse density,
	// editable-cellsize ground returns, 10 m flightline count) plus a CSV
	// summary and a PDF QA chapter, per vendor delivery clause 9.1.
	class QaParameter : public Parameter {
	public:
		QaParameter();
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

		// Output accessors used by ParameterGetter / QaHandler.
		bool doQaReport() const;
		bool doGroundReturnsRaster() const;
		coord_t targetPulseDensity() const;   // pulses per m^2 (always in m^-2)
		coord_t pulseDensityTolerance() const; // one-sided grace fraction; minDensity = target * (1 - tol)
		std::shared_ptr<Alignment> qaAlign10m();
		std::shared_ptr<Alignment> groundReturnAlign();

	private:
		Title _title{ "Acquisition QA Report" };

		CheckBox _doQaReport{ "Generate QA report", "qa-report",
			"Generate the acquisition QA report (clause 9.1): pulse density, ground returns, "
			"and flightline count rasters, plus a summary CSV and PDF section." };

		CheckBox _doGroundReturnsRaster{ "Ground-returns raster", "qa-ground-returns",
			"Emit the per-cell ground-returns raster (clause 9.1.2). Cellsize controlled below." };

		NumericTextBoxWithUnits _groundReturnCellSize{ "Ground-returns cellsize:",
			"qa-ground-cellsize", 2.0,
			"Cellsize for the ground-returns raster. Common values: 1, 2, 5 (metric) or 3, 6, 15 (foot)." };

		NumericTextBox _targetPulseDensity{ "Target pulse density (pulses/m^2):",
			"qa-target-pulse-density", 8.0,
			"Target pulse density used by the compliance check (clause 9.1.4). Default 8 pulses/m^2 (USGS QL2)." };

		NumericTextBox _pulseDensityTolerance{ "Pulse-density tolerance (fraction):",
			"qa-pulse-density-tolerance", 0.01,
			"Negative-side grace fraction for clause 9.1.4(i). Compliance is one-sided: a cell is compliant when density >= target * (1 - tolerance). Default 0.01 (1% grace for edge-rounding artifacts). Set 0 for strict density >= target." };

		std::shared_ptr<Alignment> _qaAlign10m;
		std::shared_ptr<Alignment> _groundReturnAlign;

		bool _runPrepared = false;
	};
}

#endif
