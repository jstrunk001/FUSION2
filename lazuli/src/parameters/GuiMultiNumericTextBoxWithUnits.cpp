#include"param_pch.hpp"
#include"GuiMultiNumericTextBoxWithUnits.hpp"
#include"GuiNumericTextBoxWithUnits.hpp"
#include"LazuliParameters.hpp"

namespace lazuli {
	MultiNumericTextBoxWithUnits::MultiNumericTextBoxWithUnits(const std::string& guiDesc, const std::string& cmdName, const std::string& defaultValue)
		: GuiCmdElement(guiDesc, cmdName), _boostString(defaultValue)
	{
		_cachedValues.reserve(LAZULI_MAX_STRATUM_COUNT);
		importFromBoost();
	}
	MultiNumericTextBoxWithUnits::MultiNumericTextBoxWithUnits(const std::string& guiDesc, const std::string& cmdName,
		const std::string& defaultValue, const std::string& cmdDescription)
		: GuiCmdElement(guiDesc, cmdName, cmdDescription), _boostString(defaultValue)
	{
		importFromBoost();
	}
	void MultiNumericTextBoxWithUnits::addToCmd(BoostOptDesc& visible, BoostOptDesc& hidden)
	{
		addToCmdBase(visible, hidden, &_boostString);
	}
	std::ostream& MultiNumericTextBoxWithUnits::printToIni(std::ostream& o) const
	{
		o << _cmdName << "=";
		for (auto& buffer : _buffers) {
			o << buffer.asText() << ",";
		}
		o << "\n";
		return o;
	}
	bool MultiNumericTextBoxWithUnits::renderGui()
	{
		bool changed = _window();
		ImGui::Text(_guiDesc.c_str());
		ImGui::SameLine();
		if (ImGui::Button(("Change##" + _cmdName).c_str())) {
			_displayWindow = true;
		}
		displayHelp();
		for (auto& buffer : _buffers) {
			ImGui::Text(buffer.asText());
			ImGui::SameLine();
			ParameterManager& pm = parameterManager();
			const std::string& label = _useVertUnits ? pm.vertUnitPlural() : pm.unitPlural();
			ImGui::Text(label.c_str());
		}
		return changed;
	}
	void MultiNumericTextBoxWithUnits::useVertUnits(bool b) {
		_useVertUnits = b;
		// Propagate to existing inner buffers so the "Change" popup also
		// renders with the correct unit label.  New buffers added via
		// _addBuffer() inherit the flag too.
		for (auto& buffer : _buffers) {
			buffer.useVertUnits(b);
		}
	}
	bool MultiNumericTextBoxWithUnits::importFromBoost()
	{
		if (!_boostString.size()) {
			return false;
		}
		std::stringstream tokenizer{ _boostString };
		std::string temp;
		std::vector<double> numericStrata;
		while (std::getline(tokenizer, temp, ',')) {
			if (temp.size() == 0) {
				continue;
			}
			try {
				numericStrata.push_back(std::stod(temp));
			}
			catch (const std::invalid_argument&) {
				LazuliLogger::getLogger().logError("Unable to interpret " + temp + " as a number");
				numericStrata.clear();
				break;
			}
		}
		if (numericStrata.size()) {
			std::sort(numericStrata.begin(), numericStrata.end());
			_buffers.clear();
			for (size_t i = 0; i < numericStrata.size(); ++i) {
				_addBuffer();
				_buffers.back().setValue(numericStrata[i]);
			}
		}
		_boostString.clear();
		_cache();
		return true;
	}
	void MultiNumericTextBoxWithUnits::setValue(const std::string& values)
	{
		_boostString = values;
		importFromBoost();
	}
	void MultiNumericTextBoxWithUnits::updateUnits()
	{
		ParameterManager& pm = parameterManager();
		if (!pm.prevUnits().isConsistent(pm.outUnits())) {
			for (auto& buffer : _buffers) {
				buffer.updateUnits();
			}
			_cache();
		}
	}
	const std::vector<coord_t>& MultiNumericTextBoxWithUnits::cachedValues() const
	{
		return _cachedValues;
	}
	void MultiNumericTextBoxWithUnits::_cache()
	{
		_cachedValues.clear();
		std::set<coord_t> uniqueValues;
		for (auto& buffer : _buffers) {
			coord_t v;
			try {
				v = std::stod(buffer.asText());
				uniqueValues.insert(v);
			}
			catch (const std::invalid_argument&) {}
		}
		for (coord_t v : uniqueValues) {
			_cachedValues.push_back(v);
		}

		std::sort(_cachedValues.begin(), _cachedValues.end());
		_buffers.clear();
		for (size_t i = 0; i < _cachedValues.size(); ++i) {
			_addBuffer();
			_buffers.back().setValue(_cachedValues[i]);
		}
	}
	void MultiNumericTextBoxWithUnits::_addBuffer()
	{
		std::string label = "##" + _cmdName + std::to_string(_buffers.size());
		_buffers.emplace_back("", label, 0);
		_buffers.back().useVertUnits(_useVertUnits);
	}
	bool MultiNumericTextBoxWithUnits::_window()
	{
		if (!_displayWindow) {
			return false;
		}
		ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize;
		std::string label = "##" + _cmdName + "window";
		if (!ImGui::Begin(label.c_str(), &_displayWindow, flags)) {
			ImGui::End();
			return false;
		}
		bool needenddisabled = false;
		if (_buffers.size() >= LAZULI_MAX_STRATUM_COUNT) {
			ImGui::BeginDisabled();
			needenddisabled = true;
		}
		if (ImGui::Button("Add")) {
			_addBuffer();
		}
		if (needenddisabled) {
			ImGui::EndDisabled();
		}
		if (ImGui::Button("Remove All")) {
			_buffers.clear();
			_addBuffer();
		}
		ImGui::SameLine();
		if (ImGui::Button("Done")) {
			_cache();
			_displayWindow = false;
		}

		bool changed = false;
		std::list<NumericTextBoxWithUnits>::iterator slatedForDeletion = _buffers.end();
		int idx = -1;
		for (auto it = _buffers.begin(); it != _buffers.end(); ++it) {
			idx++;
			changed = it->renderGui() || changed;
			ImGui::SameLine();
			std::string label = "Remove##" + std::to_string(idx);
			if (ImGui::Button(label.c_str())) {
				slatedForDeletion = it;
			}
		}

		if (slatedForDeletion != _buffers.end()) {
			_buffers.erase(slatedForDeletion);
		}

		ImGui::End();

		return changed;
	}
}