#pragma once
#ifndef LP_PIPELINECOMMAND_H
#define LP_PIPELINECOMMAND_H

// Turns the settings of the FUSION2 Pipeline tab into a pipeline.exe command line, and back.
// Nothing here draws anything or starts a program. All text, paths included, is UTF-8.

#include<filesystem>
#include<map>
#include<string>
#include<vector>

namespace lazuli {

	//---- what the FUSION2 stages are and which options they read ----
	//The tables are in PipelineStages.cpp. Adding a stage or an option there is enough for it to
	//appear in the interface, be checked, and be passed on.

	enum class PipelineArtifact { pointCloud, raster, table };

	enum class PipelineOptionKind {
		flag,       //given or not given, with no value
		number,
		positive,   //a number above zero
		integer,    //a whole number above zero
		numberList, //numbers with commas between
		text,
		choice      //one of a few fixed values
	};

	struct PipelineOptionSpec {
		std::string name;  //as on the command line, without the slash
		std::string label; //as shown in the interface
		PipelineOptionKind kind;
		std::string help;
		size_t listLength = 0;            //for numberList, the exact count wanted, or 0 for any
		std::vector<std::string> choices; //for choice
	};

	struct PipelineStageOption {
		std::string name;         //a PipelineOptionSpec
		std::string defaultValue; //what the tool uses when the option is not given, as shown to the user
	};

	struct PipelineStageSpec {
		std::string name;
		std::string label;
		std::string help;
		PipelineArtifact reads;
		PipelineArtifact makes;
		bool usesGround; //subtracts a ground model from point elevations
		bool makesGround;
		std::vector<PipelineStageOption> options;
	};

	const std::vector<PipelineStageSpec>& pipelineStages();
	const PipelineStageSpec* findPipelineStage(const std::string& name);

	//options read by stages
	const std::vector<PipelineOptionSpec>& pipelineStageOptions();
	//options read by pipeline itself, apart from those with their own field in PipelineSettings
	const std::vector<PipelineOptionSpec>& pipelineRunOptions();
	const PipelineOptionSpec* findPipelineOption(const std::string& name);

	//---- settings ----

	struct PipelineSettings {
		std::string toolsFolder;
		std::string input;
		std::string output;
		std::string processingFolder; //empty for <output>/_processing
		std::string ground;
		std::string tileWidth = "1000";
		std::string tileHeight = "1000";
		std::string buffer = "50";
		std::string threads = "4";
		std::vector<std::string> stages;
		//option name to value, for stage and run options. A flag that is on has the value "true".
		//Options of stages that are not in the chain are kept here but not passed on.
		std::map<std::string, std::string> options;
		//arguments of an opened run that this program has no control for, passed on unchanged
		std::vector<std::string> extraArguments;

		bool operator==(const PipelineSettings&) const = default;
	};

	enum class PipelineAction {
		run,         //start, or resume when the folder already has a run: the command is the same
		retryFailed,
		rebuild,
		plan
	};

	std::string pipelineProcessingFolder(const PipelineSettings& settings);

	//the options that the chosen stages read, each once, in table order
	std::vector<PipelineOptionSpec> activeStageOptions(const std::vector<std::string>& stages);
	//"gridmetrics 10, canopymodel 1", or only the value when every chosen stage has the same one
	std::string describeOptionDefault(const std::string& option, const std::vector<std::string>& stages);

	//---- checking ----

	struct PipelineProblems {
		std::vector<std::string> errors;   //the run cannot start
		std::vector<std::string> warnings; //it can, but probably not as intended
	};

	//the same rules pipeline.exe applies. Returns an empty string when the chain is fine.
	std::string checkStageChain(const std::vector<std::string>& stages, bool inputIsRaster);

	//Does not look at the disk.
	PipelineProblems checkPipelineSettings(const PipelineSettings& settings, bool inputIsRaster);

	//A raster file, or a folder with rasters and no point files. Reads the folder listing.
	bool pipelineInputIsRaster(const std::filesystem::path& input);

	//---- command line ----

	//arguments after the program name
	std::vector<std::string> pipelineArguments(const PipelineSettings& settings, PipelineAction action);

	//quotes an argument so that a Windows program reads back exactly the same text
	std::string quoteWindowsArgument(const std::string& argument);
	std::string windowsCommandLine(const std::string& program, const std::vector<std::string>& arguments);

	//for pasting into PowerShell
	std::string powerShellCommandLine(const std::string& program, const std::vector<std::string>& arguments);

	//Reads settings from the command recorded in run_info.json. toolsFolder is left empty.
	//Options that only say how to run once (rebuild, retryfailed, plan) are left out, so that resuming an
	//opened run never starts it over.
	PipelineSettings settingsFromArguments(const std::vector<std::string>& arguments);

	//---- saving ----

	std::string pipelineSettingsToIni(const PipelineSettings& settings);
	PipelineSettings pipelineSettingsFromIni(const std::string& text);
}

#endif
