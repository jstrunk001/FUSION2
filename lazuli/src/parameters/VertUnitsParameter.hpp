#pragma once
#ifndef LP_VERTUNITSPARAMETER_H
#define LP_VERTUNITSPARAMETER_H

#include"Parameter.hpp"
#include<future>
#include<optional>

namespace lazuli {

	namespace VertUnitRadio {
		enum {
			SAME    = 0,
			METERS  = 1,
			INTFEET = 2,
			USFEET  = 3,
			CUSTOM  = 4
		};
	}

	class VertUnitDecider {
	public:
		int operator()(const std::string& s) const;
		std::string operator()(int i) const;
	};

	class VertUnitsParameter : public Parameter {
	public:
		VertUnitsParameter();
		LAZULI_PARAMETER_REGISTER_DECLARE;

		void addToCmd(BoostOptDesc& visible, BoostOptDesc& hidden) override;
		std::ostream& printToIni(std::ostream& o) override;
		ParamCategory getCategory() const override;
		void renderGui() override;
		void importFromBoost() override;
		void updateUnits() override;
		bool prepareForRun() override;
		void cleanAfterRun() override;
		void reset() override;

		// Returns scale factor k: z_output = z_las * k, converting LAS Z (in lasZUnit)
		// to the user-selected output vertical unit. When mode=SAME, target=horizUnit.
		double scaleFactor(const LinearUnit& lasZUnit, const LinearUnit& horizUnit) const;

		// Returns the LinearUnit the user picked for vertical/Z output, used for
		// labelling height-metric filenames and stratum names. For SAME or CUSTOM
		// modes there is no semantic preset to expose, so the fallback is horizUnit
		// (CUSTOM users get the cosmetic label of their horizontal unit; the runtime
		// scale factor from scaleFactor() still drives the actual values).
		LinearUnit targetVertUnit(const LinearUnit& horizUnit) const;
		bool isCustomMode() const { return _mode.currentSelection() == VertUnitRadio::CUSTOM; }

	private:
		Title _title{ "Output Vertical Units" };
		RadioSelect<VertUnitDecider, int> _mode{
			"",
			"vert-unit",
			"Linear unit for output height and elevation metrics. Z from LAS is converted\n"
			"automatically from its detected CRS unit to this target unit.\n"
			"\tValues: same, meters, intfeet, ussurvey, custom\n"
			"\tDefault: same (output Z uses the same unit as horizontal output)" };
		NumericTextBox _scale{
			"Scale factor k  (z_output = z_las * k)",
			"vert-scale",
			1.0,
			"Custom scale factor for converting LAS Z values to output Z units.\n"
			"\tOnly used when vert-unit=custom; overrides automatic detection." };

		// Cat 22 preview — async-sampled native LAS Z unit, used by renderGui
		// to show a realistic scale factor k without blocking the GUI frame.
		// The future is launched lazily on the first frame that sees a
		// non-empty LAS specifier set; until it resolves, renderGui falls
		// back to assuming LAS Z == horizontal output unit. At runtime the
		// authoritative k still comes from LazuliParameters::vertScaleFactor().
		mutable std::shared_future<std::optional<LinearUnit>> _nativeZFuture;
		// Outer optional = "async sample completed?"; inner = future's result
		// (may be empty if no LAS Z unit could be detected). The .cpp at
		// renderGui() depends on this nested shape to distinguish three states:
		// not started, completed-with-unit, completed-with-nothing.
		mutable std::optional<std::optional<LinearUnit>> _nativeZCached;
	};
}

#endif
