#include"param_pch.hpp"
#include"GuiRadioBoolean.hpp"

namespace lazuli {

	RadioBoolean::RadioBoolean(const std::string& cmdName, const std::string& trueDisplayString, const std::string& falseDisplayString)
		: GuiCmdElement("", cmdName), _trueDisplayString(trueDisplayString + "##" + _cmdName), _falseDisplayString(falseDisplayString + "##" + _cmdName)
	{
	}
	RadioBoolean::RadioBoolean(const std::string& cmdName, const std::string& trueDisplayString, const std::string& falseDisplayString, const std::string& cmdDescription)
		: GuiCmdElement("", cmdName, cmdDescription), _trueDisplayString(trueDisplayString), _falseDisplayString(falseDisplayString)
	{
	}
	void RadioBoolean::addToCmd(BoostOptDesc& visible, BoostOptDesc& hidden)
	{
		addToCmdBase(visible, hidden, &_boostState);
	}
	std::ostream& RadioBoolean::printToIni(std::ostream& o) const
	{
		// Always emit an explicit value so a user's choice of the "false" branch
		// (e.g. Common Metrics) round-trips through the ini. Previously we only
		// wrote the line when _radio == TRUE, which meant unchecking a default-true
		// option couldn't be persisted.
		o << _cmdName << "=" << (_radio == TRUE_RADIO ? "1" : "0") << "\n";
		return o;
	}
	bool RadioBoolean::renderGui()
	{
		bool changed = false;
		if (_trueFirst) {
			changed = ImGui::RadioButton(_trueDisplayString.c_str(), &_radio, TRUE_RADIO) || changed;
			ImGui::SameLine();
			changed = ImGui::RadioButton(_falseDisplayString.c_str(), &_radio, FALSE_RADIO) || changed;
		}
		else {
			changed = ImGui::RadioButton(_falseDisplayString.c_str(), &_radio, FALSE_RADIO) || changed;
			ImGui::SameLine();
			changed = ImGui::RadioButton(_trueDisplayString.c_str(), &_radio, TRUE_RADIO) || changed;
		}
		displayHelp();
		return changed;
	}
	bool RadioBoolean::importFromBoost()
	{
		if (_boostState) {
			_radio = TRUE_RADIO;
		}
		else {
			_radio = FALSE_RADIO;
		}
		return true;
	}
	bool RadioBoolean::currentState() const
	{
		return _radio == TRUE_RADIO;
	}
	void RadioBoolean::setState(bool b)
	{
		// Keep _radio and _boostState in sync so callers can use setState() in
		// the parameter's constructor to establish a per-instance default that
		// survives importFromBoost() when the flag is absent from ini/CLI.
		_radio = b ? TRUE_RADIO : FALSE_RADIO;
		_boostState = b;
	}
	void RadioBoolean::displayFalseFirst()
	{
		_trueFirst = false;
	}
}