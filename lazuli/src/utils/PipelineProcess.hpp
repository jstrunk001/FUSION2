#pragma once
#ifndef LP_PIPELINEPROCESS_H
#define LP_PIPELINEPROCESS_H

// Finds, starts, watches, and stops FUSION2's pipeline.exe. Nothing here draws anything.

#include"PipelineCommand.hpp"

#include<cstdint>
#include<filesystem>
#include<memory>
#include<optional>
#include<string>
#include<vector>

namespace lazuli {

	//A program that runs pipelines, and what has to come before the pipeline options on its command line.
	struct PipelineProgram {
		std::filesystem::path path;
		std::vector<std::string> leadingArguments;
		bool found = false;
	};

	//The one place that knows which program runs pipelines and how it is called.
	PipelineProgram findPipelineProgram(const std::filesystem::path& folder);

	//what is known about a tools folder
	struct PipelineTools {
		std::filesystem::path folder;
		PipelineProgram program;
		bool found = false;
		std::string version;               //empty when the folder does not say
		std::vector<std::string> missing;  //stage programs that are not in the folder
	};

	//The folder holding pipeline.exe. The folder of the running Lazuli comes first, since a combined
	//release puts both programs together, then the remembered folder. Empty when neither has it.
	std::filesystem::path findPipelineToolsFolder(const std::filesystem::path& programFolder, const std::filesystem::path& remembered);

	//looks at which files the folder holds
	PipelineTools inspectPipelineTools(const std::filesystem::path& folder);

	//The complete command, used both to start a run and to show a command line to copy.
	struct PipelineLaunch {
		std::filesystem::path program;
		std::vector<std::string> arguments;
	};
	PipelineLaunch pipelineLaunch(const PipelineTools& tools, const PipelineSettings& settings, PipelineAction action);

	//the folder this program runs from
	std::filesystem::path thisProgramFolder();

	//A started program. Letting go of this object does not end the program: it runs on, also after Lazuli closes.
	class PipelineProcess {
	public:
		//Starts a program with no window and its output added to logFile. Null when it could not start, with the reason in error.
		static std::unique_ptr<PipelineProcess> start(const std::filesystem::path& program, const std::vector<std::string>& arguments,
			const std::filesystem::path& logFile, std::string& error);
		~PipelineProcess();
		PipelineProcess(const PipelineProcess&) = delete;
		PipelineProcess& operator=(const PipelineProcess&) = delete;

		uint32_t processId() const { return _processId; }
		bool isRunning() const;
		//empty while the program is running
		std::optional<uint32_t> exitCode() const;
		const std::filesystem::path& logFile() const { return _logFile; }

		//Ends the program and every program it started, and nothing else.
		bool forceStop();
		//waits up to this long for it to end
		bool waitFor(uint32_t milliseconds) const;

	private:
		PipelineProcess() = default;
		void* _process = nullptr;
		void* _job = nullptr;
		uint32_t _processId = 0;
		std::filesystem::path _logFile;
	};

	//Asks the run in this processing folder to stop after the tiles it is working on.
	bool requestPipelineStop(const std::filesystem::path& processingFolder);
	bool pipelineStopRequested(const std::filesystem::path& processingFolder);

	struct PipelineExitMessage {
		bool isProblem = false;
		std::string text;
	};
	//afterForceStop: the program was ended from here, so its exit code says nothing
	PipelineExitMessage describePipelineExit(uint32_t exitCode, bool afterForceStop);

	//the end of a text file, starting at a whole line
	std::string readFileTail(const std::filesystem::path& file, size_t maxBytes);
}

#endif
