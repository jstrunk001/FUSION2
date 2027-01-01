#include"param_pch.hpp"
#include"VertUnitsParameter.hpp"
#include"ParameterGetter.hpp"
#include"LasFileParameter.hpp"

namespace lazuli {

	LAZULI_PARAMETER_REGISTER_DEFINE(VertUnitsParameter);

	// VertUnitDecider ---------------------------------------------------------

	int VertUnitDecider::operator()(const std::string& s) const {
		static const std::regex samePattern{   ".*same.*",  std::regex::icase };
		static const std::regex customPattern{ ".*cust.*",  std::regex::icase };
		static const std::regex meterPattern{  ".*m.*",     std::regex::icase };
		static const std::regex usPattern{     ".*us.*",    std::regex::icase };
		static const std::regex feetPattern{   ".*f.*",     std::regex::icase };

		// Order matters: check specific patterns before broader ones
		if (std::regex_match(s, samePattern))   return VertUnitRadio::SAME;
		if (std::regex_match(s, customPattern)) return VertUnitRadio::CUSTOM;
		if (std::regex_match(s, meterPattern))  return VertUnitRadio::METERS;
		if (std::regex_match(s, usPattern))     return VertUnitRadio::USFEET;
		if (std::regex_match(s, feetPattern))   return VertUnitRadio::INTFEET;
		return VertUnitRadio::SAME;
	}

	std::string VertUnitDecider::operator()(int i) const {
		switch (i) {
		case VertUnitRadio::METERS:  return "meters";
		case VertUnitRadio::INTFEET: return "intfeet";
		case VertUnitRadio::USFEET:  return "ussurvey";
		case VertUnitRadio::CUSTOM:  return "custom";
		default:                     return "same";
		}
	}

	// VertUnitsParameter ------------------------------------------------------

	void VertUnitsParameter::reset() { *this = VertUnitsParameter(); }

	VertUnitsParameter::VertUnitsParameter() {
		_mode.addOption("Same as Horizontal", VertUnitRadio::SAME,    VertUnitRadio::SAME);
		_mode.addOption("Meters",             VertUnitRadio::METERS,  VertUnitRadio::METERS);
		_mode.addOption("International Feet", VertUnitRadio::INTFEET, VertUnitRadio::INTFEET);
		_mode.addOption("US Survey Feet",     VertUnitRadio::USFEET,  VertUnitRadio::USFEET);
		_mode.addOption("Custom",             VertUnitRadio::CUSTOM,  VertUnitRadio::CUSTOM);

		_title.addHelpText(
			"The unit for output height and elevation metrics.\n\n"
			"By default, output Z values match the horizontal output unit. Override this when "
			"you want heights reported in a different unit (e.g., horizontal in US survey feet "
			"but heights in meters).\n\n"
			"The input LAS Z unit is detected automatically from the LAS file's CRS; the scale "
			"factor k converting LAS Z to the target output unit is computed at run time. "
			"Select 'Custom' to override k directly.");
	}

	void VertUnitsParameter::addToCmd(BoostOptDesc& visible, BoostOptDesc& hidden) {
		_mode.addToCmd(visible, hidden);
		_scale.addToCmd(visible, hidden);
	}

	std::ostream& VertUnitsParameter::printToIni(std::ostream& o) {
		_mode.printToIni(o);
		_scale.printToIni(o);
		return o;
	}

	ParamCategory VertUnitsParameter::getCategory() const {
		return ParamCategory::process;
	}

	void VertUnitsParameter::renderGui() {
		_title.renderGui();
		_mode.renderGui();

		int mode = _mode.currentSelection();

		// For preset modes, auto-populate _scale with a preview k.
		//
		// Cat 22 preview accuracy: the first time this tab is rendered with a
		// non-empty LAS specifier set we kick off an async sample of ~10 LAS
		// headers (LasFileParameter::sampleNativeZUnit) to detect the native
		// LAS Z unit. Until the sample resolves we fall back to assuming
		// LAS Z == horizontal output unit (so k = 1.0 for matching inputs).
		// Once it resolves the cached value is used on every frame and the
		// preview k becomes the real run-time k. The authoritative k used at
		// run time is still computed by LazuliParameters::vertScaleFactor().
		//
		// Do NOT call pm.lasExtents() here: lasExtents() invokes prepareForRun
		// which scans every LAS file, and renderGui runs every ImGui frame —
		// that would freeze the GUI thread for minutes on reasonably sized
		// inputs (see LazuliGui.hpp:691 for the same warning in the spatial
		// map code). sampleNativeZUnit intentionally avoids prepareForRun.
		if (mode != VertUnitRadio::CUSTOM) {
			const LinearUnit& horizUnit = parameterManager().outUnits();

			LinearUnit targetZUnit;
			if      (mode == VertUnitRadio::SAME)    targetZUnit = horizUnit;
			else if (mode == VertUnitRadio::METERS)  targetZUnit = linearUnitPresets::meter;
			else if (mode == VertUnitRadio::INTFEET) targetZUnit = linearUnitPresets::internationalFoot;
			else if (mode == VertUnitRadio::USFEET)  targetZUnit = linearUnitPresets::usSurveyFoot;
			else                                     targetZUnit = horizUnit;

			// Lazily kick off the native-Z probe once we have at least one
			// specifier. The future runs on a worker thread via std::async;
			// subsequent frames just poll with wait_for(0) — cheap.
			if (!_nativeZCached.has_value() && !_nativeZFuture.valid()) {
				LasFileParameter& lasParam = parameterManager().getParam<LasFileParameter>();
				if (!lasParam.hasAnySpecifier()) {
					// No files specified yet — don't launch the probe; try again
					// on a later frame.
				}
				else {
					_nativeZFuture = std::async(std::launch::async,
						[&lasParam]() { return lasParam.sampleNativeZUnit(10); }
					).share();
				}
			}
			if (!_nativeZCached.has_value() && _nativeZFuture.valid()) {
				if (_nativeZFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
					_nativeZCached = _nativeZFuture.get();
				}
			}

			// If we have a sampled native LAS Z unit, use it; otherwise fall
			// back to the pre-Cat-22-preview behaviour (assume LAS Z = horiz).
			LinearUnit lasZUnit = horizUnit;
			if (_nativeZCached.has_value() && _nativeZCached->has_value()) {
				lasZUnit = _nativeZCached->value();
			}

			_scale.setValue(lasZUnit.convertOneFromThis(1.0, targetZUnit));
		}

		// Always render the scale field; disable editing for presets so the user
		// can see the computed value but not override it without selecting Custom.
		if (mode == VertUnitRadio::CUSTOM) {
			_scale.renderGui();
		} else {
			ImGui::BeginDisabled();
			_scale.renderGui();
			ImGui::EndDisabled();
		}
	}

	void VertUnitsParameter::importFromBoost() {
		_mode.importFromBoost();
		_scale.importFromBoost();
	}

	void VertUnitsParameter::updateUnits() {
		// Preset modes compute k on the fly; custom k is user-intentional.
	}

	bool VertUnitsParameter::prepareForRun() {
		if (_mode.currentSelection() == VertUnitRadio::CUSTOM) {
			double k = _scale.getValueLogErrors();
			if (k <= 0.0) {
				LazuliLogger::getLogger().logError(
					"Vertical unit scale factor (vert-scale) must be positive. Got: "
					+ std::to_string(k));
				return false;
			}
		}
		return true;
	}

	void VertUnitsParameter::cleanAfterRun() {}

	double VertUnitsParameter::scaleFactor(const LinearUnit& lasZUnit, const LinearUnit& horizUnit) const {
		int m = _mode.currentSelection();
		if (m == VertUnitRadio::CUSTOM) return _scale.getValueLogErrors();

		LinearUnit targetZUnit;
		if      (m == VertUnitRadio::SAME)    targetZUnit = horizUnit;
		else if (m == VertUnitRadio::METERS)  targetZUnit = linearUnitPresets::meter;
		else if (m == VertUnitRadio::INTFEET) targetZUnit = linearUnitPresets::internationalFoot;
		else if (m == VertUnitRadio::USFEET)  targetZUnit = linearUnitPresets::usSurveyFoot;
		else return 1.0;

		// k = number of target-Z units in 1 LAS-Z unit: z_output = z_las * k
		return lasZUnit.convertOneFromThis(1.0, targetZUnit);
	}

	LinearUnit VertUnitsParameter::targetVertUnit(const LinearUnit& horizUnit) const {
		switch (_mode.currentSelection()) {
		case VertUnitRadio::METERS:  return linearUnitPresets::meter;
		case VertUnitRadio::INTFEET: return linearUnitPresets::internationalFoot;
		case VertUnitRadio::USFEET:  return linearUnitPresets::usSurveyFoot;
		case VertUnitRadio::SAME:
		case VertUnitRadio::CUSTOM:
		default:                     return horizUnit;
		}
	}
}
