#pragma once
#ifndef LP_GUINUMERICTEXTBOXWITHUNITS_H
#define LP_GUINUMERICTEXTBOXWITHUNITS_H

#include"GuiCmdElement.hpp"

namespace lazuli {

	//a parameter which is a number, which can be specified on in a text input in the gui, or on the command line
	class NumericTextBoxWithUnits : public GuiCmdElement {
	public:
		using FloatBuffer = std::array<char, LAZULI_NUMERIC_BUFFER_SIZE>;

		NumericTextBoxWithUnits(const std::string& guiDesc, const std::string& cmdName, coord_t defaultValue);
		NumericTextBoxWithUnits(const std::string& guiDesc, const std::string& cmdName, coord_t defaultValue, const std::string& cmdDescription);

		void addToCmd(BoostOptDesc& visible,
			BoostOptDesc& hidden) override;
		std::ostream& printToIni(std::ostream& o) const override;

		bool renderGui() override;
		bool importFromBoost() override;

		void updateUnits();
		const char* asText() const;
		coord_t getValueLogErrors() const;

		void copyFrom(const NumericTextBoxWithUnits& other);
		void setValue(coord_t v);
		void setError();

		// Cat 22 followup: when true, the GUI label next to the number reads the
		// user's vert-unit (e.g. "Feet") instead of the horizontal user-units.
		// Use for vertical quantities (heights, strata break values, canopy
		// cutoffs).  Defaults to false so horizontal widgets (cellsize, footprint,
		// topo-scale) keep their current behavior with no caller change.
		void useVertUnits(bool b) { _useVertUnits = b; }
		bool usesVertUnits() const { return _useVertUnits; }

	private:
		coord_t _boostValue;
		FloatBuffer _buffer;
		bool _useVertUnits = false;

		std::string truncDtoS(coord_t v) const;
	};
}

#endif