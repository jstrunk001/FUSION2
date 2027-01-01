#include"param_pch.hpp"
#include"FlightlineParameter.hpp"
#include"ParameterGetter.hpp"

namespace lazuli {

	LAZULI_PARAMETER_REGISTER_DEFINE(FlightlineParameter);

	FlightlineParameter::FlightlineParameter() = default;

	void FlightlineParameter::reset() {
		*this = FlightlineParameter();
	}

	void FlightlineParameter::addToCmd(BoostOptDesc& visible, BoostOptDesc& hidden) {
		_doFlightlineVector.addToCmd(visible, hidden);
	}

	std::ostream& FlightlineParameter::printToIni(std::ostream& o) {
		_doFlightlineVector.printToIni(o);
		return o;
	}

	ParamCategory FlightlineParameter::getCategory() const {
		return ParamCategory::process;
	}

	void FlightlineParameter::renderGui() {
		_title.renderGui();
		_doFlightlineVector.renderGui();
	}

	void FlightlineParameter::importFromBoost() {
		_doFlightlineVector.importFromBoost();
	}

	void FlightlineParameter::updateUnits() {}

	bool FlightlineParameter::prepareForRun() {
		_runPrepared = true;
		return true;
	}

	void FlightlineParameter::cleanAfterRun() {
		_runPrepared = false;
	}

	bool FlightlineParameter::doFlightlineVector() const {
		return _doFlightlineVector.currentState();
	}
}
