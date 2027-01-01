#pragma once
#ifndef LP_COMPUTERPARAMETER_H
#define LP_COMPUTERPARAMETER_H

#include"Parameter.hpp"

namespace lazuli {
	class ComputerParameter : public Parameter {
	public:

		ComputerParameter();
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

		int nThread() const;
		bool verboseLogging() const;

        bool isDebugNoInput() const;

	private:
		static int _defaultNThread();

		Title _title{ "Computer-Specific Options" };

		NumericTextBox _thread{ "Number of Threads:","thread", (double)_defaultNThread(),
		"The number of threads to run Lazuli on. Defaults to the number of cores on the computer" };
		std::string _threadCmd = "thread";

		InvertedCheckBox _verbose{ "Verbose Logging","no-verbose",
			"When enabled, writes detailed diagnostic information to the processing log." };
	};
}

#endif