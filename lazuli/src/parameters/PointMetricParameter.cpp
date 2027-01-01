#include"param_pch.hpp"
#include"PointMetricParameter.hpp"
#include"ParameterGetter.hpp"
#include"BandMetricParameter.hpp"

namespace lazuli {

	LAZULI_PARAMETER_REGISTER_DEFINE(PointMetricParameter);
	void PointMetricParameter::reset()
	{
		*this = PointMetricParameter();
	}

	PointMetricParameter::PointMetricParameter() {
		_advMetrics.displayFalseFirst();
		_advMetrics.setState(true); // default to All Metrics (Common Metrics stays available in GUI)

		_whichReturns.addCombo(DONT_SKIP, DONT_SKIP, 2, "Both");
		_whichReturns.addCombo(DO_SKIP, DONT_SKIP, 0, "All Returns");
		_whichReturns.addCombo(DONT_SKIP, DO_SKIP, 1, "First Returns");

		// Cat 22 followup: canopy cutoff and stratum breaks are vertical
		// quantities; their GUI unit labels must track vert-unit, not the
		// horizontal user-units (which the widgets default to).
		_canopyCutoff.useVertUnits(true);
		_strata.useVertUnits(true);

		_canopyCutoff.addHelpText("Many point metrics are either calculated only on canopy points, or treat canopy points specially in some other way.\n\n"
			"A canopy point is defined as being above some specific height, which you specify here.");
		_doStrata.addHelpText("Some metrics are calculated on specific height bands; for example, on all returns between 8 and 16 meters above the ground."
			"These numbers specify those bands.");
		_advMetrics.addHelpText(
			"Controls whether Lazuli computes the smaller Common set or the full All-Metrics set "
			"of spectral (R, G, B, NIR) band metrics.\n\n"
			"Point metrics always use the full FUSION2 gridmetrics set, in four groups that can "
			"each be turned off: height (ht_*), cover and counts, intensity (int_*), and strata.");
		_whichReturns.addHelpText("Depending on the application, you may want point metrics to be calculated either on first returns only, or on all returns.\n\n"
			"You can control that with this selection.");
	}
	void PointMetricParameter::addToCmd(BoostOptDesc& visible,
		BoostOptDesc& hidden) {
		_canopyCutoff.addToCmd(visible, hidden);
		_strata.addToCmd(visible, hidden);
		_advMetrics.addToCmd(visible, hidden);
		_whichReturns.addToCmd(visible, hidden);
		_doHeightMetrics.addToCmd(visible, hidden);
		_doStrata.addToCmd(visible, hidden);
		_doCoverMetrics.addToCmd(visible, hidden);
		_doIntensityMetrics.addToCmd(visible, hidden);
		_exactHeights.addToCmd(visible, hidden);
		_legacyMetricFiles.addToCmd(visible, hidden);
	}
	std::ostream& PointMetricParameter::printToIni(std::ostream& o) {
		_canopyCutoff.printToIni(o);
		_strata.printToIni(o);
		_advMetrics.printToIni(o);
		_whichReturns.printToIni(o);
		_doHeightMetrics.printToIni(o);
		_doStrata.printToIni(o);
		_doCoverMetrics.printToIni(o);
		_doIntensityMetrics.printToIni(o);
		_exactHeights.printToIni(o);
		_legacyMetricFiles.printToIni(o);
		return o;
	}
	ParamCategory PointMetricParameter::getCategory() const {
		return ParamCategory::process;
	}
	void PointMetricParameter::renderGui() {
		_title.renderGui();

		ImGui::BeginChild("stratumleft", ImVec2(ImGui::GetContentRegionAvail().x * 0.5f - 2, ImGui::GetContentRegionAvail().y), false, 0);
		_canopyCutoff.renderGui();
		_advMetrics.renderGui();
		ImGui::Text("Calculate Metrics Using:");
		_whichReturns.renderGui();
		_doHeightMetrics.renderGui();
		_doCoverMetrics.renderGui();
		_doIntensityMetrics.renderGui();
		_exactHeights.renderGui();
		_legacyMetricFiles.renderGui();
		parameterManager().renderGui<BandMetricParameter>();
		ImGui::EndChild();

		ImGui::SameLine();
		ImGui::BeginChild("stratumright", ImVec2(ImGui::GetContentRegionAvail().x - 2, ImGui::GetContentRegionAvail().y), true, 0);
		_doStrata.renderGui();
		if (_doStrata.currentState()) {
			_strata.renderGui();
		}
		ImGui::EndChild();
	}
	void PointMetricParameter::updateUnits() {
		ParameterManager& pm = parameterManager();
		// Cat 22 followup: canopy cutoff and stratum breaks are vertical
		// quantities, so the feet/meter defaults are keyed on the vert-unit
		// (not horizontal user-units which Cat 11 originally watched).  When
		// the user toggles vert-unit, refresh both fields to the new unit's
		// preferred defaults instead of leaving the previous values relabelled.
		if (!pm.prevVertUnits().isConsistent(pm.vertUnits())) {
			bool feet = !pm.vertUnits().isConsistent(linearUnitPresets::meter);
			_canopyCutoff.setValue(feet ? 6.0 : 2.0);
			_strata.setValue(feet ? "3,5,10,15,30,60,90,120,150" : "0.5,1,2,4,8,16,32,48,64");
		}
		else {
			_canopyCutoff.updateUnits();
			_strata.updateUnits();
		}
	}
	void PointMetricParameter::importFromBoost() {

		_canopyCutoff.importFromBoost();
		_strata.importFromBoost();
		_advMetrics.importFromBoost();
		_whichReturns.importFromBoost();
		_doHeightMetrics.importFromBoost();
		_doStrata.importFromBoost();
		_doCoverMetrics.importFromBoost();
		_doIntensityMetrics.importFromBoost();
		_exactHeights.importFromBoost();
		_legacyMetricFiles.importFromBoost();
	}
	bool PointMetricParameter::prepareForRun() {

		if (_runPrepared) {
			return true;
		}

		ParameterManager& pm = parameterManager();

		LazuliLogger& log = LazuliLogger::getLogger();
		if (std::isnan(_canopyCutoff.getValueLogErrors())) {
			return false;
		}
		if (_canopyCutoff.getValueLogErrors() < 0) {
			log.logWarning("Canopy cutoff is negative. Is this intentional?");
		}

		if (!pm.doPointMetrics()) {
			_runPrepared = true;
			return true;
		}

		if (_doStrata.currentState()) {
			if (_strata.cachedValues().size()) {
				auto to_string_with_precision = [](coord_t v)->std::string {
					//all this nonsense should get a non-scientific notation representation with at most two places after the decimal point, but trailing 0s removed
					std::ostringstream out;
					out.precision(2);
					out << std::fixed;
					out << v;
					std::string s = out.str();
					s.erase(s.find_last_not_of('0') + 1, std::string::npos);
					s.erase(s.find_last_not_of('.') + 1, std::string::npos);
					return s;
				};
				const std::vector<coord_t>& strata = _strata.cachedValues();
				_strataNames.clear();
				// Cat 22 followup: stratum names label vertical heights so the
				// "_Meters"/"_Feet" suffix must come from the vertical output
				// unit (vert-unit), not the horizontal user-units that drive
				// pm.unitPlural().  For vert-unit=SAME the two are identical
				// and behavior is unchanged.
				_strataNames.push_back("LessThan" + to_string_with_precision(strata[0]) + pm.vertUnitPlural());
				for (size_t i = 1; i < strata.size(); ++i) {
					_strataNames.push_back(to_string_with_precision(strata[i - 1]) + "To" + to_string_with_precision(strata[i]) + pm.vertUnitPlural());
				}
				_strataNames.push_back("GreaterThan" + to_string_with_precision(strata[strata.size() - 1]) + pm.vertUnitPlural());
			}
		}

		_runPrepared = true;
		return true;
	}
	void PointMetricParameter::cleanAfterRun() {
		_runPrepared = false;
	}
	bool PointMetricParameter::doAllReturns() const
	{
		return _whichReturns.currentState(ALL_RETURNS) == DONT_SKIP;
	}
	bool PointMetricParameter::doFirstReturns() const
	{
		return _whichReturns.currentState(FIRST_RETURNS) == DONT_SKIP;
	}
	const std::vector<coord_t>& PointMetricParameter::strata() const
	{
		return _strata.cachedValues();
	}
	const std::vector<std::string>& PointMetricParameter::strataNames()
	{
		prepareForRun();
		return _strataNames;
	}
	coord_t PointMetricParameter::canopyCutoff() const
	{
		return _canopyCutoff.getValueLogErrors();
	}
	bool PointMetricParameter::doStratumMetrics() const
	{
		return _doStrata.currentState();
	}
	bool PointMetricParameter::doAdvancedPointMetrics() const
	{
		return _advMetrics.currentState();
	}
	bool PointMetricParameter::doHeightMetrics() const
	{
		return _doHeightMetrics.currentState();
	}
	bool PointMetricParameter::doCoverMetrics() const
	{
		return _doCoverMetrics.currentState();
	}
	bool PointMetricParameter::doIntensityMetrics() const
	{
		return _doIntensityMetrics.currentState();
	}
	bool PointMetricParameter::doExactHeights() const
	{
		return _exactHeights.currentState();
	}
	bool PointMetricParameter::doLegacyMetricFiles() const
	{
		return _legacyMetricFiles.currentState();
	}
}
