#pragma once
#ifndef LP_NAME_PARAMETER_H
#define LP_NAME_PARAMETER_H

#include"Parameter.hpp"

namespace lazuli {

	class NameParameter : public Parameter {
	public:

		NameParameter();
		LAZULI_PARAMETER_REGISTER_DECLARE;

		void addToCmd(BoostOptDesc& visible,
			BoostOptDesc& hidden) override;

		std::ostream& printToIni(std::ostream& o) override;

		ParamCategory getCategory() const override;

		void renderGui() override;

		void importFromBoost() override;
		void updateUnits() override;

		bool prepareForRun() override;
		void cleanAfterRun() override;

		void reset() override;

		const std::string& name();
		bool prependName() const;

	private:
		TextBox _name{ "Name of Run:","name",
		"The name of the run. If specified, will be included in the filenames and metadata." };
		CheckBox _prependName{ "Prepend run name to output filenames", "prepend-name",
			"When checked, the run name will be prepended to each output filename." };

		std::string _nameString;
		bool _runPrepared = false;
	};
}

#endif