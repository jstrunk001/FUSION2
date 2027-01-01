#pragma once
#ifndef LP_MULTINUMERICTEXTBOXWITHUNITS_H
#define LP_MULTINUMERICTEXTBOXWITHUNITS_H

#include"GuiCmdElement.hpp"


namespace lazuli {

	class NumericTextBoxWithUnits;

	class MultiNumericTextBoxWithUnits : public GuiCmdElement {
	public:
		MultiNumericTextBoxWithUnits(const std::string& guiDesc, const std::string& cmdName, const std::string& defaultValue);
		MultiNumericTextBoxWithUnits(const std::string& guiDesc, const std::string& cmdName, const std::string& defaultValue, const std::string& cmdDescription);

		void addToCmd(BoostOptDesc& visible,
			BoostOptDesc& hidden) override;
		std::ostream& printToIni(std::ostream& o) const override;

		bool renderGui() override;
		bool importFromBoost() override;

		void updateUnits();
		// Reset to a new comma-separated default string (bypasses unit conversion)
		void setValue(const std::string& values);
		const std::vector<coord_t>& cachedValues() const;

		// Cat 22 followup: when true, the GUI label next to each value reads the
		// user's vert-unit (e.g. "Feet") instead of the horizontal user-units.
		// Use for vertical-quantity lists (stratum break heights).  Propagates
		// to each inner NumericTextBoxWithUnits buffer so the "Change" popup
		// also shows the correct unit.
		void useVertUnits(bool b);
		bool usesVertUnits() const { return _useVertUnits; }

	private:
		static constexpr size_t LAZULI_MAX_STRATUM_COUNT = 16;
		std::list<NumericTextBoxWithUnits> _buffers;
		std::string _boostString;
		std::vector<coord_t> _cachedValues;

		bool _displayWindow = false;
		bool _useVertUnits = false;

		void _cache();
		void _addBuffer();
		bool _window();
	};
}

#endif