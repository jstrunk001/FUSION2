#include"PipelineSession.hpp"

#include<algorithm>
#include<fstream>
#include<sstream>

namespace lazuli {

	PipelineSession::PipelineSession(const std::filesystem::path& programFolder, std::shared_ptr<const RunProcessChecker> checker, int pollMs)
		: _programFolder(programFolder), _checker(checker ? checker : std::make_shared<RunProcessChecker>()), _watcher(_checker, pollMs)
	{
		settings.stages = { "groundfilter", "canopymodel", "canopymaxima" };
	}

	void PipelineSession::_applyTools()
	{
		std::filesystem::path found = findPipelineToolsFolder(_programFolder, pathFromUtf8(settings.toolsFolder));
		_ownTools = !found.empty() && found == _programFolder;
		_tools = inspectPipelineTools(found.empty() ? pathFromUtf8(settings.toolsFolder) : found);
	}

	void PipelineSession::_applyFolder()
	{
		_watched = _opened.empty() ? pathFromUtf8(pipelineProcessingFolder(settings)) : _opened;
		_snapshot.reset();
		_stopAsked = false;
		_watcher.watch(_watched);
	}

	void PipelineSession::update(bool typing)
	{
		//1. settings that changed
		if (!typing && (!_applied || settings != *_applied)) {
			bool first = !_applied;
			if (first || settings.toolsFolder != _applied->toolsFolder) {
				_applyTools();
			}
			if (first || settings.input != _applied->input) {
				std::filesystem::path input = pathFromUtf8(settings.input);
				_inputIsRaster = false;
				_rasterCheck = {};
				if (!input.empty()) {
					//listing a folder of many files can take a while
					_rasterCheck.start([input]() { return pipelineInputIsRaster(input); });
				}
			}
			if (first || pipelineProcessingFolder(settings) != pipelineProcessingFolder(*_applied)) {
				if (!first) {
					_opened.clear();
					_message = {};
				}
				_applyFolder();
			}
			_applied = settings;
			_problems = checkPipelineSettings(settings, _inputIsRaster);
		}
		if (std::optional<bool> isRaster = _rasterCheck.take()) {
			_inputIsRaster = *isRaster;
			_problems = checkPipelineSettings(settings, _inputIsRaster);
		}

		//2. the run folder
		if (auto fresh = _watcher.snapshot()) {
			_snapshot = fresh;
		}

		//3. the end of a program started from here
		if (_process && !_processReported) {
			if (std::optional<uint32_t> code = _process->exitCode()) {
				_processReported = true;
				_stopAsked = false;
				_message = describePipelineExit(*code, _forced);
				if (_processAction == PipelineAction::plan && *code == 0) {
					_message = { false, "The tiles are on the map. Nothing has been processed yet." };
				}
				_watcher.pollSoon();
			}
		}

		//4. A starting pipeline removes stop.request, and may do so just after it was written here. Ask again.
		if (_stopAsked && _snapshot && _snapshot->processStatus == RunProcessStatus::alive && _stopRepeats < 3) {
			auto now = std::chrono::steady_clock::now();
			if (now - _stopChecked > std::chrono::seconds(1)) {
				_stopChecked = now;
				if (!pipelineStopRequested(_watched)) {
					_stopRepeats++;
					requestPipelineStop(_watched);
				}
			}
		}
	}

	bool PipelineSession::_ownProcessIsHere() const
	{
		return _process && _processFolder == _watched && _process->isRunning();
	}

	bool PipelineSession::isRunning() const
	{
		return _ownProcessIsHere() || (_snapshot && (_snapshot->processStatus == RunProcessStatus::alive ||
			_snapshot->processStatus == RunProcessStatus::otherComputer));
	}

	bool PipelineSession::hasRun() const
	{
		return _snapshot && _snapshot->cannotRead.empty() && _snapshot->hasRunInfo &&
			(_snapshot->hasState || (_snapshot->info.state != RunState::planned && _snapshot->info.state != RunState::unknown));
	}

	bool PipelineSession::isWatchOnly() const
	{
		return !_opened.empty() || (_snapshot && _snapshot->hasRunInfo && _snapshot->info.engine != "FUSION2");
	}

	bool PipelineSession::needsOtherComputerConfirmation() const
	{
		return !_ownProcessIsHere() && _snapshot && _snapshot->processStatus == RunProcessStatus::otherComputer;
	}

	std::string PipelineSession::statusText() const
	{
		if (_watched.empty()) {
			return "Choose an output folder, or open an existing run.";
		}
		if (!_snapshot) {
			return "Reading the run folder...";
		}
		const RunSnapshot& s = *_snapshot;
		if (s.cannotRead.size()) {
			return "This folder holds a run that cannot be read, and it is left as it is: " + s.cannotRead +
				". Choose another output folder to start a new run.";
		}
		if (_ownProcessIsHere() && s.processStatus != RunProcessStatus::alive) {
			return _processAction == PipelineAction::plan ? "Working out the tiles..." : "Starting...";
		}
		if (!s.hasRunInfo) {
			return "No run in this output folder yet.";
		}
		switch (s.processStatus) {
		case RunProcessStatus::alive: {
			if (_stopAsked) {
				return "Stopping after the tiles in progress.";
			}
			std::string started = s.info.startedAt.substr(0, 16);
			std::replace(started.begin(), started.end(), 'T', ' ');
			return "Running since " + started + ". Time left: " + (s.secondsLeft ? describeDuration(*s.secondsLeft) : "not known yet") + ".";
		}
		case RunProcessStatus::crashed:
			return "The run ended before it was finished, and its program is gone. Finished tiles are kept. Resume continues with the rest.";
		case RunProcessStatus::otherComputer:
			return "Running on " + s.info.computer + " when last recorded (" + s.info.updatedAt + "). Programs on other computers cannot be checked from here.";
		default:
			break;
		}
		switch (s.info.state) {
		case RunState::planned: return "Tiles are planned. Nothing has been processed yet.";
		case RunState::finished: return "Finished.";
		case RunState::finishedWithFailures: return "Finished, with failed tiles or damaged input files.";
		case RunState::stopped: return "Stopped. Resume continues with the tiles that are left.";
		default: return "The run is in an unknown state: " + s.info.stateText;
		}
	}

	std::string PipelineSession::whyNot(PipelineAction action) const
	{
		if (!_tools.found) {
			return "pipeline.exe was not found. Choose the FUSION2 tools folder.";
		}
		if (_problems.errors.size()) {
			return _problems.errors.front();
		}
		for (const std::string& stage : settings.stages) {
			if (std::find(_tools.missing.begin(), _tools.missing.end(), stage) != _tools.missing.end()) {
				return stage + ".exe is not in the FUSION2 tools folder.";
			}
		}
		if (_rasterCheck.busy()) {
			return "Looking at the input files...";
		}
		if (!_snapshot) {
			return "Reading the run folder...";
		}
		if (_snapshot->cannotRead.size()) {
			return "The output folder holds a run that cannot be read. Choose another output folder.";
		}
		if (isWatchOnly()) {
			return "This run was not made by these settings, so it can only be watched.";
		}
		if (_ownProcessIsHere() || _snapshot->processStatus == RunProcessStatus::alive) {
			return "The run is going.";
		}
		switch (action) {
		case PipelineAction::plan:
			return hasRun() ? "This output folder already has a run, and its tiles are shown." : "";
		case PipelineAction::retryFailed:
			return _snapshot->counts.failed ? "" : "There are no failed tiles.";
		case PipelineAction::rebuild:
			return hasRun() ? "" : "There is nothing to redo yet.";
		default:
			return "";
		}
	}

	bool PipelineSession::launch(PipelineAction action, bool confirmedOtherComputer)
	{
		std::string reason = whyNot(action);
		if (reason.size()) {
			_message = { true, reason };
			return false;
		}
		//the last look at the folder can be a second old, so look again before starting a second program in it
		if (std::optional<RunInfo> info = readRunInfo(_watched)) {
			RunProcessStatus status = runProcessStatus(*info, *_checker);
			if (status == RunProcessStatus::alive || (status == RunProcessStatus::otherComputer && !confirmedOtherComputer)) {
				_message = { true, "Another program is already working in this folder." };
				_watcher.pollSoon();
				return false;
			}
		}
		std::string error;
		PipelineLaunch command = pipelineLaunch(_tools, settings, action);
		auto process = PipelineProcess::start(command.program, command.arguments, logFile(), error);
		if (!process) {
			_message = { true, error };
			return false;
		}
		_process = std::move(process);
		_processFolder = _watched;
		_processAction = action;
		_processReported = false;
		_forced = false;
		_stopAsked = false;
		_message = {};
		_watcher.pollSoon();
		return true;
	}

	std::string PipelineSession::whyNotStop() const
	{
		if (!isRunning()) {
			return "Nothing is running.";
		}
		return isStopping() ? "Already stopping." : "";
	}

	bool PipelineSession::stop()
	{
		if (whyNotStop().size()) {
			return false;
		}
		if (!requestPipelineStop(_watched)) {
			_message = { true, "Could not write stop.request in " + pathToUtf8(_watched) + "." };
			return false;
		}
		_stopAsked = true;
		_stopRepeats = 0;
		_stopChecked = std::chrono::steady_clock::now();
		return true;
	}

	bool PipelineSession::canForceStop() const
	{
		return _ownProcessIsHere();
	}

	bool PipelineSession::forceStop()
	{
		if (!canForceStop()) {
			return false;
		}
		_forced = _process->forceStop();
		return _forced;
	}

	bool PipelineSession::open(const std::filesystem::path& picked)
	{
		std::filesystem::path found = findProcessingFolder(picked);
		if (found.empty()) {
			_message = { true, "There is no run in " + pathToUtf8(picked) + "." };
			return false;
		}
		std::optional<RunInfo> info = readRunInfo(found);
		const bool usable = info && info->engine == "FUSION2" && RunFolderReader(found, _checker).poll()->cannotRead.empty();
		if (usable) {
			PipelineSettings opened = settingsFromArguments(info->command);
			opened.toolsFolder = settings.toolsFolder;
			//the folder may have been moved since the run, so its place on disk decides, not the recorded command
			if (pathFromUtf8(pipelineProcessingFolder(opened)) != found) {
				if (found.filename() == "_processing") {
					opened.output = pathToUtf8(found.parent_path());
					opened.processingFolder.clear();
				}
				else {
					opened.processingFolder = pathToUtf8(found);
				}
			}
			settings = opened;
		}
		//update() forgets an opened folder when the output folder changes, so the folder is set after it
		update();
		const bool settingsLeadHere = usable && pathFromUtf8(pipelineProcessingFolder(settings)) == found;
		_opened = settingsLeadHere ? std::filesystem::path() : found;
		if (_watched != found) {
			_applyFolder();
		}
		_message = {};
		_watcher.pollSoon();
		return true;
	}

	bool PipelineSession::saveSettings(const std::filesystem::path& file) const
	{
		std::filesystem::path temporary = file;
		temporary += ".tmp";
		{
			std::ofstream out(temporary, std::ios::binary);
			out << pipelineSettingsToIni(settings);
			out.flush();
			if (!out) {
				return false;
			}
		}
		std::error_code ec;
		std::filesystem::rename(temporary, file, ec);
		return !ec;
	}

	bool PipelineSession::loadSettings(const std::filesystem::path& file)
	{
		std::ifstream in(file, std::ios::binary);
		if (!in) {
			return false;
		}
		std::stringstream text;
		text << in.rdbuf();
		settings = pipelineSettingsFromIni(text.str());
		return true;
	}
}
