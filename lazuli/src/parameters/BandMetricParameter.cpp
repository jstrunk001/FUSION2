#include"param_pch.hpp"
#include"BandMetricParameter.hpp"
#include"ParameterGetter.hpp"
#include"GuiCheckBox.hpp"

namespace lazuli {

	LAZULI_PARAMETER_REGISTER_DEFINE(BandMetricParameter);

	void BandMetricParameter::reset()
	{
		*this = BandMetricParameter();
	}

	BandMetricParameter::BandMetricParameter() {}

	void BandMetricParameter::addToCmd(BoostOptDesc& visible, BoostOptDesc& hidden)
	{
		// intensity-metrics is still accepted so older commands and .ini files
		// run, but it is hidden: intensity metrics are now the int_* bands of
		// the point metrics (skip-intensity-metrics turns them off)
		_doIntensity.addToCmd(hidden, hidden);
		_doSpectral.addToCmd(visible, hidden);
	}

	std::ostream& BandMetricParameter::printToIni(std::ostream& o)
	{
		_doSpectral.printToIni(o);
		return o;
	}

	ParamCategory BandMetricParameter::getCategory() const
	{
		return ParamCategory::process;
	}

	void BandMetricParameter::renderGui()
	{
		_doSpectral.renderGui();
	}

	void BandMetricParameter::importFromBoost()
	{
		_doIntensity.importFromBoost();
		_doSpectral.importFromBoost();
	}

	void BandMetricParameter::updateUnits() {}

	bool BandMetricParameter::prepareForRun()
	{
		if (_doIntensity.currentState()) {
			LazuliLogger::getLogger().logMessage("intensity-metrics is no longer needed: intensity metrics are the int_* bands "
				"of the point metrics and are on by default (skip-intensity-metrics turns them off).");
		}
		return true;
	}

	void BandMetricParameter::cleanAfterRun() {}

	bool BandMetricParameter::doIntensityMetrics() const
	{
		return _doIntensity.currentState();
	}

	bool BandMetricParameter::doSpectralMetrics() const
	{
		return _doSpectral.currentState();
	}
}
