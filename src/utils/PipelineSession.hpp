#pragma once
#ifndef LP_PIPELINESESSION_H
#define LP_PIPELINESESSION_H

// The decisions behind the FUSION2 Pipeline tab: which folder is being watched, what may be done with it,
// and the run that was started. Nothing here draws anything, so tests can use it directly.

#include"PipelineCommand.hpp"
#include"PipelineProcess.hpp"
#include"RunFolder.hpp"

#include<chrono>
#include<functional>

namespace lazuli {

	//A value worked out on its own thread. Dropping this object does not wait for the thread.
	template<class T>
	class BackgroundValue {
	public:
		void start(std::function<T()> work) {
			auto state = std::make_shared<State>();
			_state = state;
			std::thread([state, work]() {
				T value = work();
				std::lock_guard<std::mutex> lock{ state->mutex };
				state->value = std::move(value);
			}).detach();
		}
		bool busy() const { return _state != nullptr; }
		//the value, once, when it is ready
		std::optional<T> take() {
			if (!_state) {
				return std::nullopt;
			}
			std::optional<T> out;
			{
				std::lock_guard<std::mutex> lock{ _state->mutex };
				out.swap(_state->value);
			}
			if (out) {
				_state.reset();
			}
			return out;
		}
	private:
		struct State {
			std::mutex mutex;
			std::optional<T> value;
		};
		std::shared_ptr<State> _state;
	};

	class PipelineSession {
	public:
		//programFolder is where Lazuli runs from. It is looked in first for the FUSION2 tools.
		explicit PipelineSession(const std::filesystem::path& programFolder,
			std::shared_ptr<const RunProcessChecker> checker = nullptr, int pollMs = 1000);

		//May be changed at any time. update() notices.
		PipelineSettings settings;

		//Call once per drawn frame. While the user is typing, changed paths are left alone until done.
		void update(bool typing = false);

		const PipelineTools& tools() const { return _tools; }
		bool usesOwnToolsFolder() const { return _ownTools; }
		const PipelineProblems& problems() const { return _problems; }

		//---- the run being watched ----
		std::filesystem::path folder() const { return _watched; }
		std::shared_ptr<const RunSnapshot> snapshot() const { return _snapshot; }
		bool isRunning() const;   //here, or on another computer as far as can be told
		bool hasRun() const;      //something was processed already, so starting means resuming
		bool isWatchOnly() const; //the run does not belong to the settings, so it can be looked at but not resumed
		std::string statusText() const;

		//---- actions ----
		//why the action is not possible now, or an empty string when it is
		std::string whyNot(PipelineAction action) const;
		//the run may still be going on a computer that cannot be checked, so the user has to confirm
		bool needsOtherComputerConfirmation() const;
		bool launch(PipelineAction action, bool confirmedOtherComputer = false);

		std::string whyNotStop() const;
		bool stop();
		bool isStopping() const { return _stopAsked && isRunning(); }
		bool canForceStop() const;
		bool forceStop();

		//Takes an output folder or processing folder. Fills in the settings when the run is a readable FUSION2 run.
		bool open(const std::filesystem::path& picked);

		//the result of the last action, for the user
		const PipelineExitMessage& message() const { return _message; }
		std::filesystem::path logFile() const { return _watched / "pipeline_output.txt"; }

		bool saveSettings(const std::filesystem::path& file) const;
		bool loadSettings(const std::filesystem::path& file);

	private:
		void _applyTools();
		void _applyFolder();
		bool _ownProcessIsHere() const;

		std::filesystem::path _programFolder;
		std::shared_ptr<const RunProcessChecker> _checker;
		RunFolderWatcher _watcher;
		std::shared_ptr<const RunSnapshot> _snapshot;

		std::optional<PipelineSettings> _applied; //the settings that the values below were worked out from
		PipelineTools _tools;
		bool _ownTools = false;
		PipelineProblems _problems;
		BackgroundValue<bool> _rasterCheck;
		bool _inputIsRaster = false;
		std::filesystem::path _watched;
		std::filesystem::path _opened; //a folder picked with open() that the settings do not lead to

		std::unique_ptr<PipelineProcess> _process;
		std::filesystem::path _processFolder;
		PipelineAction _processAction = PipelineAction::run;
		bool _processReported = false;
		bool _forced = false;
		bool _stopAsked = false;
		int _stopRepeats = 0;
		std::chrono::steady_clock::time_point _stopChecked;
		PipelineExitMessage _message;
	};
}

#endif
