#include"param_pch.hpp"
#include"QaParameter.hpp"
#include"ParameterGetter.hpp"

namespace lazuli {

	LAZULI_PARAMETER_REGISTER_DEFINE(QaParameter);

	QaParameter::QaParameter() {
		_doGroundReturnsRaster.setState(true); // default ON when QA is enabled (clause 9.1.2 requirement)
	}

	void QaParameter::reset() {
		*this = QaParameter();
	}

	void QaParameter::addToCmd(BoostOptDesc& visible, BoostOptDesc& hidden) {
		_doQaReport.addToCmd(visible, hidden);
		_doGroundReturnsRaster.addToCmd(visible, hidden);
		_groundReturnCellSize.addToCmd(visible, hidden);
		_targetPulseDensity.addToCmd(visible, hidden);
		_pulseDensityTolerance.addToCmd(visible, hidden);
	}

	std::ostream& QaParameter::printToIni(std::ostream& o) {
		_doQaReport.printToIni(o);
		_doGroundReturnsRaster.printToIni(o);
		_groundReturnCellSize.printToIni(o);
		_targetPulseDensity.printToIni(o);
		_pulseDensityTolerance.printToIni(o);
		return o;
	}

	ParamCategory QaParameter::getCategory() const {
		return ParamCategory::process;
	}

	void QaParameter::renderGui() {
		_title.renderGui();
		_doQaReport.renderGui();
		if (_doQaReport.currentState()) {
			_doGroundReturnsRaster.renderGui();
			if (_doGroundReturnsRaster.currentState()) {
				_groundReturnCellSize.renderGui();
			}
			_targetPulseDensity.renderGui();
			_pulseDensityTolerance.renderGui();
		}
	}

	void QaParameter::importFromBoost() {
		_doQaReport.importFromBoost();
		_doGroundReturnsRaster.importFromBoost();
		_groundReturnCellSize.importFromBoost();
		_targetPulseDensity.importFromBoost();
		_pulseDensityTolerance.importFromBoost();
	}

	void QaParameter::updateUnits() {
		ParameterManager& pm = parameterManager();
		if (!pm.prevUnits().isConsistent(pm.outUnits())) {
			// Flip default ground-returns cellsize when output unit changes (Cat 11 pattern).
			bool feet = !pm.outUnits().isConsistent(linearUnitPresets::meter);
			_groundReturnCellSize.setValue(feet ? 6.0 : 2.0);
		}
		else {
			_groundReturnCellSize.updateUnits();
		}
	}

	bool QaParameter::prepareForRun() {
		if (_runPrepared) {
			return true;
		}
		if (!_doQaReport.currentState()) {
			_runPrepared = true;
			return true;
		}

		ParameterManager& pm = parameterManager();
		LazuliLogger& log = LazuliLogger::getLogger();
		const Alignment& metricAlign = *pm.metricAlign();
		const LinearUnit& outU = pm.outUnits();

		// Fixed 10 m pulse/flightline alignment, snapped to metric-grid origin.
		coord_t tenMeters = linearUnitPresets::meter.convertOneFromThis(10.0, metricAlign.crs().getXYLinearUnits());
		_qaAlign10m = std::make_shared<Alignment>(metricAlign,
			metricAlign.xOrigin(), metricAlign.yOrigin(), tenMeters, tenMeters);

		if (_doGroundReturnsRaster.currentState()) {
			coord_t userCS = _groundReturnCellSize.getValueLogErrors();
			if (std::isnan(userCS) || userCS <= 0) {
				log.logError("QA ground-returns cellsize must be positive");
				return false;
			}
			coord_t cellsizeProj = outU.convertOneFromThis(userCS, metricAlign.crs().getXYLinearUnits());
			_groundReturnAlign = std::make_shared<Alignment>(metricAlign,
				metricAlign.xOrigin(), metricAlign.yOrigin(), cellsizeProj, cellsizeProj);
		}

		coord_t tgt = _targetPulseDensity.getValueLogErrors();
		coord_t tol = _pulseDensityTolerance.getValueLogErrors();
		if (std::isnan(tgt) || tgt <= 0) {
			log.logError("QA target pulse density must be positive");
			return false;
		}
		if (std::isnan(tol) || tol < 0 || tol >= 1) {
			log.logError("QA pulse-density tolerance must be in [0, 1)");
			return false;
		}

		_runPrepared = true;
		return true;
	}

	void QaParameter::cleanAfterRun() {
		_qaAlign10m.reset();
		_groundReturnAlign.reset();
		_runPrepared = false;
	}

	bool QaParameter::doQaReport() const {
		return _doQaReport.currentState();
	}
	bool QaParameter::doGroundReturnsRaster() const {
		return _doQaReport.currentState() && _doGroundReturnsRaster.currentState();
	}
	coord_t QaParameter::targetPulseDensity() const {
		return _targetPulseDensity.getValueLogErrors();
	}
	coord_t QaParameter::pulseDensityTolerance() const {
		return _pulseDensityTolerance.getValueLogErrors();
	}
	std::shared_ptr<Alignment> QaParameter::qaAlign10m() {
		prepareForRun();
		return _qaAlign10m;
	}
	std::shared_ptr<Alignment> QaParameter::groundReturnAlign() {
		prepareForRun();
		return _groundReturnAlign;
	}
}
