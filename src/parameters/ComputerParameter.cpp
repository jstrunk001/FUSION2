#include"param_pch.hpp"
#include"ComputerParameter.hpp"

namespace lazuli {

	LAZULI_PARAMETER_REGISTER_DEFINE(ComputerParameter);
	void ComputerParameter::reset()
	{
		*this = ComputerParameter();
	}

	ComputerParameter::ComputerParameter() {
		_thread.addHelpText("This controls how many independent threads to run the Lazuli process on.\n\n"
			"On most computers, this should be set to 2 or 3 below the number of logical cores on the machine.\n\n"
			"If Lazuli is causing your computer to slow down, considering lowering this.");
		_verbose.addHelpText("When enabled, writes extended diagnostic information to the processing log.\n\n"
			"Useful for troubleshooting crashes or unexpected output. Produces a much larger log file.");
	}
	void ComputerParameter::addToCmd(BoostOptDesc& visible,
		BoostOptDesc& hidden) {
		_thread.addToCmd(visible, hidden);
		_verbose.addToCmd(visible, hidden);
	}
	std::ostream& ComputerParameter::printToIni(std::ostream& o) {
		_thread.printToIni(o);
		_verbose.printToIni(o);
		return o;
	}
	ParamCategory ComputerParameter::getCategory() const {
		return ParamCategory::computer;
	}
	void ComputerParameter::renderGui() {
		_title.renderGui();
		_thread.renderGui();
		_verbose.renderGui();
	}
	void ComputerParameter::importFromBoost() {
		_thread.importFromBoost();
		_verbose.importFromBoost();
	}
	void ComputerParameter::updateUnits() {}
	bool ComputerParameter::prepareForRun() {
		if ((int)_thread.getValueLogErrors() <= 0) {
			LazuliLogger& log = LazuliLogger::getLogger();
			log.logError("Number of threads must be positive");
			return false;
		}
		return true;
	}
	void ComputerParameter::cleanAfterRun() {}
	int ComputerParameter::nThread() const
	{
		return (int)_thread.getValueLogErrors();
	}

	int ComputerParameter::_defaultNThread() {
		int out = std::thread::hardware_concurrency();
		return out > 2 ? out - 2 : 1;
	}
	bool ComputerParameter::verboseLogging() const
	{
		return _verbose.currentState();
	}
}