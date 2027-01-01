#include"LazuliLogger.hpp"
#include"../imgui/imgui.h"
#include"LazuliOSSpecific.hpp"
#include"..\utils\LazuliFonts.hpp"

namespace lazuli {

	void centerAlignTitle(const std::string& s) {
		ImGui::PushFont(LazuliFonts::getBoldFont());

		float size = ImGui::CalcTextSize(s.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0f;
		float avail = ImGui::GetContentRegionAvail().x;
		float offset = (avail - size) * 0.5f;
		if (offset > 0.0f) {
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offset);
		}
		ImGui::Text(s.c_str());

		ImGui::PopFont();
	}
	void renderDuration(std::chrono::duration<long long, std::nano> duration) {
		namespace chr = std::chrono;
		std::stringstream ss;
		ss << chr::duration_cast<chr::hours>(duration).count();
		ss << ":";

		auto minutes = chr::duration_cast<chr::minutes>(duration).count() % 60;
		auto seconds = chr::duration_cast<chr::seconds>(duration).count() % 60;

		auto insertZeroes = [](auto x) {
			if (x < 10) {
				return "0" + std::to_string(x);
			}
			return std::to_string(x);
		};

		ss << insertZeroes(minutes);
		ss << ":";
		ss << insertZeroes(seconds);

		ImGui::Text(ss.str().c_str());
	}

	LazuliLogger& LazuliLogger::getLogger()
	{
		static LazuliLogger log;
		return log;
	}
	void LazuliLogger::renderGui()
	{
		std::scoped_lock lock{ *_mut };
		_updateEllipsis();
		ImGui::BeginChild("logger main progress", ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y * 0.5f), true, 0);
		centerAlignTitle("Progress");

		/*
		if (_verboseTimers.size()) {
			ImGui::SameLine();
			ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x - 150);
			if (ImGui::Button("Detailed Runtime")) {
				_displayVerboseBenchmark = true;
			}
		}
		*/


		for (int i = (int)_progressTracker.size() - 1; i >= 0; --i) {

			const std::string& name = _progressTracker.at(i);

			ImGui::Text(name.c_str());
			ImGui::SameLine();
			// Widened step-name column (was 0.3 → step names overflowed into the
			// "Done!" column once Cat-XX/BF-XX progress messages got longer).
			ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x * 0.55f);
			ImGui::Text(_incrementStrings.at(i).c_str());

			if (!_mainProgressTimers[i].has_value()) {
				continue;
			}

			BenchmarkInfo& bench = _mainProgressTimers[i].value();

			ImGui::SameLine();
			ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x * 0.68f);
			renderDuration(bench.timeSinceStart());

			if (i == _progressTracker.size() - 1 && _totalForTask) {
				ImGui::SameLine();
				ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x * 0.82f);
				ImGui::Text("Est. Time Left (This Step): ");
				ImGui::SameLine();
				auto meanTime = bench.meanDuration();
				if (!meanTime.has_value()) {
					ImGui::Text("???");
				}
				else {
					Duration estimate = (meanTime.value() * _totalForTask) / _nThread - bench.timeSinceStart();
					if (estimate.count() < 0) {
						if (_totalForTask - _currentOutOfTotal < _nThread) {
							ImGui::Text("Soon");
						}
						else {
							ImGui::Text("???");
						}
					}
					else {
						renderDuration(estimate);
					}
				}
			}
		}
		ImGui::EndChild();

		// Persistent alert banner (e.g. CRS/units mismatch)
		if (!_alertBanner.empty()) {
			ImGui::PushStyleColor(ImGuiCol_Button,    ImVec4(0.55f, 0.05f, 0.05f, 1.0f));
			ImGui::PushStyleColor(ImGuiCol_Text,      ImVec4(1.0f,  1.0f,  1.0f,  1.0f));
			ImGui::Spacing();
			ImGui::TextWrapped("[!] %s", _alertBanner.c_str());
			ImGui::Spacing();
			ImGui::PopStyleColor(2);
		}

		_renderTileMap();

		_renderMessages();

		if (_displayVerboseBenchmark) {
			_renderVerboseBenchmarkWindow();
		}
	}
	void LazuliLogger::setProgress(const std::string& displayString, int total, bool needTimer)
	{
		std::scoped_lock lock{ *_mut };
		if (_progressTracker.size()) {
			size_t previdx = _progressTracker.size() - 1;
			_progressTracker[previdx] = _lastProgressNoEllipsis + "...";
			_incrementStrings[previdx] = "Done!";
		}

		_needTimer = needTimer;
		_lastProgressNoEllipsis = displayString;

		lazuliCout << displayString << "\n";
		_totalForTask = total;
		_progressTracker.push_back(displayString);
		_currentOutOfTotal = 0;

		_incrementStrings.push_back("");
		if (total > 0) {
			_updateIncStr();
		}

		if (_mainProgressTimers.size()) {
			if (_mainProgressTimers.back().has_value()) {
				_mainProgressTimers.back().value().stopTimer();
			}
		}
		if (needTimer) {
			_mainProgressTimers.emplace_back(std::in_place);
		}
		else {
			_mainProgressTimers.emplace_back();
		}
	}
	void LazuliLogger::incrementTask(const std::string& message)
	{
		std::scoped_lock lock{ *_mut };
		_currentOutOfTotal++;
		if (message.size()) {
			lazuliCout << message << " " << _currentOutOfTotal << "/" << _totalForTask << "\n";
		}
		if (_totalForTask > 0) {
			_updateIncStr();
		}
		if (!_mainProgressTimers.back().has_value()) {
			return;
		}
		_mainProgressTimers.back().value().endOnThisThread();
		_mainProgressTimers.back().value().beginOnThisThread();
	}
	void LazuliLogger::logMessage(const std::string& s)
	{
		std::scoped_lock lock{ *_mut };
		lazuliCout << s << "\n";
		_writeToLogFile(s);
		_messages.emplace_back(s, Message::Type::Message);
		if (_messages.size() > 100000) {
			_messages.pop_front();
		}
	}
	void LazuliLogger::logVerbose(const std::string& s)
	{
		if (!_verboseEnabled) return;
		logMessage(s);
	}
	void LazuliLogger::setVerbose(bool enabled)
	{
		std::scoped_lock lock{ *_mut };
		_verboseEnabled = enabled;
	}
	void LazuliLogger::logWarning(const std::string& s) {
		std::scoped_lock lock{ *_mut };
		lazuliCerr << s << "\n";
		_writeToLogFile(s);
		_messages.emplace_back(s, Message::Type::Warning);

	}
	void LazuliLogger::logError(const std::string& s) {
		std::scoped_lock lock{ *_mut };
		lazuliCerr << s << "\n";
		_writeToLogFile(s);
		_messages.emplace_back(s, Message::Type::Error);
	}
	void LazuliLogger::setAlertBanner(const std::string& msg) {
		std::scoped_lock lock{ *_mut };
		_alertBanner = msg;
		_writeToLogFile("ALERT: " + msg);
	}
	void LazuliLogger::clearAlertBanner() {
		std::scoped_lock lock{ *_mut };
		_alertBanner.clear();
	}
	void LazuliLogger::reset()
	{
		*this = LazuliLogger();
	}
	void LazuliLogger::beginVerboseBenchmarkTimer(const std::string& what)
	{
		std::scoped_lock lock{ *_mut };
		_verboseTimers[what].beginOnThisThread();
	}
	void LazuliLogger::pauseVerboseBenchmarkTimer(const std::string& what)
	{
		std::scoped_lock lock{ *_mut };
		_verboseTimers[what].pauseOnThisThread();
	}
	void LazuliLogger::endVerboseBenchmarkTimer(const std::string& what)
	{
		std::scoped_lock lock{ *_mut };
		_verboseTimers[what].endOnThisThread();
	}
	void LazuliLogger::turnOnVerboseBenchmarking()
	{
		_displayVerboseBenchmark = true;
	}
	void LazuliLogger::turnOffVerboseBenchmarking()
	{
		_displayVerboseBenchmark = false;
	}

	void LazuliLogger::setNThread(int nThread)
	{
		_nThread = nThread;
	}

	void LazuliLogger::initTileMap(int nrow, int ncol)
	{
		std::scoped_lock lock{ *_mut };
		_tileNRow = nrow;
		_tileNCol = ncol;
		_tileStatuses.assign(static_cast<size_t>(nrow) * ncol, TileStatus::Unknown);
	}

	void LazuliLogger::setTileStatus(size_t tile, TileStatus status)
	{
		std::scoped_lock lock{ *_mut };
		if (tile < _tileStatuses.size()) {
			_tileStatuses[tile] = status;
		}
	}

	std::vector<std::string> LazuliLogger::errorMessages() const
	{
		std::scoped_lock lock{ *_mut };
		std::vector<std::string> out;
		for (const Message& m : _messages) {
			if (m.type == Message::Type::Error) {
				out.push_back(m.msg);
			}
		}
		return out;
	}
	void LazuliLogger::initInputFiles(std::vector<InputFileRecord> files)
	{
		std::scoped_lock lock{ *_mut };
		_inputFiles = std::move(files);
		_nOutputFailures = 0;
	}

	void LazuliLogger::setInputFileStatus(size_t index, InputFileStatus status, uint64_t pointsRead, const std::string& message)
	{
		std::scoped_lock lock{ *_mut };
		if (index >= _inputFiles.size()) {
			return;
		}
		InputFileRecord& record = _inputFiles[index];
		record.status = status;
		record.pointsRead = pointsRead;
		record.message = message;
	}

	std::vector<InputFileRecord> LazuliLogger::inputFiles() const
	{
		std::scoped_lock lock{ *_mut };
		return _inputFiles;
	}

	void LazuliLogger::countOutputFailure(const std::string& what)
	{
		logError(what);
		std::scoped_lock lock{ *_mut };
		++_nOutputFailures;
	}

	size_t LazuliLogger::outputFailureCount() const
	{
		std::scoped_lock lock{ *_mut };
		return _nOutputFailures;
	}

	void LazuliLogger::setLogFile(const std::filesystem::path& fileName)
	{
		_logFile = std::ofstream(fileName);
	}

	void LazuliLogger::closeLogFile()
	{
		if (_logFile) {
			_logFile.close();
		}
	}

	LazuliLogger::LazuliLogger() : _mut(std::make_unique<std::mutex>())
	{
	}
	void LazuliLogger::_updateEllipsis()
	{
		_frameCounter = (_frameCounter + 1) % 60;
		if (!_needTimer) {
			return;
		}
		size_t idx = _progressTracker.size() - 1;
		std::string ellipsis;
		if (_frameCounter < 20) {
			ellipsis = ".";
		}
		else  if (_frameCounter < 40) {
			ellipsis = "..";
		}
		else {
			ellipsis = "...";
		}
		_progressTracker[idx] = _lastProgressNoEllipsis + ellipsis;
	}
	void LazuliLogger::_renderMessages()
	{

		bool needSep = false;

		ImGui::BeginChild("logger messages",
			ImGui::GetContentRegionAvail(),
			true, ImGuiWindowFlags_HorizontalScrollbar);

		centerAlignTitle("Messages, Warnings, and Errors");

		ImGui::PushTextWrapPos();
		for (auto it = _messages.rbegin(); it != _messages.rend(); ++it) {
			if (needSep) {
				ImGui::Separator();
			}
			it->render();
			needSep = true;
		}
		ImGui::PopTextWrapPos();
		ImGui::EndChild();
	}
	void LazuliLogger::_updateIncStr()
	{
		size_t idx = _incrementStrings.size() - 1;
		std::string str = std::to_string(_currentOutOfTotal) + "/" + std::to_string(_totalForTask);
		_incrementStrings[idx] = str;
	}
	void LazuliLogger::_renderVerboseBenchmarkWindow()
	{
		ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize;
		if (!_displayVerboseBenchmark) {
			return;
		}

		if (!ImGui::Begin("Verbose Benchmarking", &_displayVerboseBenchmark, flags)) {
			ImGui::End();
			return;
		}

		for (auto& b : _verboseTimers) {
			ImGui::Text(b.first.c_str());
			ImGui::SameLine();
			ImGui::SetCursorPosX(300);
			renderDuration(b.second.meanDuration().value_or(Duration{ 0 }));
		}

		if (ImGui::Button("OK")) {
			_displayVerboseBenchmark = false;
		}
		ImGui::SameLine();
		ImGui::SetCursorPosX(300);
		ImGui::Text("Average");

		ImGui::End();
	}
	void LazuliLogger::_writeToLogFile(const std::string& s)
	{
		if (!_logFile) {
			return;
        }
        _logFile << s << "\n";
		_logFile.flush();
	}
	inline LazuliLogger::BenchmarkInfo::BenchmarkInfo() : startTime(std::chrono::high_resolution_clock::now()), endTime(), isRunning(true) {}
	void LazuliLogger::BenchmarkInfo::stopTimer()
	{
		isRunning = false;
		endTime = std::chrono::high_resolution_clock::now();
	}
	LazuliLogger::Duration LazuliLogger::BenchmarkInfo::timeSinceStart()
	{
		if (isRunning) {
			endTime = std::chrono::high_resolution_clock::now();
		}
		return endTime - startTime;
	}
	std::optional<LazuliLogger::Duration> LazuliLogger::BenchmarkInfo::meanDuration()
	{
		if (!finishedTimers.size()) {
			return std::optional<Duration>();
		}
		Duration sum{ 0 };
		for (Duration d : finishedTimers) {
			sum += d;
		}
		return sum / finishedTimers.size();
	}
	void LazuliLogger::BenchmarkInfo::beginOnThisThread()
	{
		static std::mutex mut;
		std::scoped_lock<std::mutex> lock{ mut };
		auto thread = std::this_thread::get_id();
		if (activeTimers.contains(thread)) {
			//paused
			BenchmarkTimer& bench = activeTimers[thread];
			bench.lastStarted = std::chrono::high_resolution_clock::now();
			bench.currentlyRunning = true;
		}
		else {
			//not yet started
			activeTimers.try_emplace(thread);
		}
	}
	void LazuliLogger::BenchmarkInfo::endOnThisThread()
	{
		static std::mutex mut;
		std::scoped_lock<std::mutex> lock{ mut };
		auto thread = std::this_thread::get_id();
		
		if (!activeTimers.contains(thread)) {
			//this branch happens for the initial batch of increments, which will all have a start time the same as the global start
			activeTimers[thread] = BenchmarkTimer(startTime);
		}

		BenchmarkTimer& bench = activeTimers[thread];
		auto totalDuration = bench.beforeLastPause;
		if (bench.currentlyRunning) {
			totalDuration += std::chrono::high_resolution_clock::now() - bench.lastStarted;
		}
		finishedTimers.push_back(totalDuration);

		activeTimers.erase(thread);
	}
	void LazuliLogger::BenchmarkInfo::pauseOnThisThread()
	{
		static std::mutex mut;
		std::scoped_lock<std::mutex> lock{ mut };
		auto thread = std::this_thread::get_id();
		if (!activeTimers.contains(thread)) {
			//this branch happens for the initial batch of increments, which will all have a start time the same as the global start
			activeTimers[thread] = BenchmarkTimer(startTime);
		}
		BenchmarkTimer& bench = activeTimers[thread];
		auto now = std::chrono::high_resolution_clock::now();
		bench.beforeLastPause += now - bench.lastStarted;
		bench.currentlyRunning = false;
	}
	void LazuliLogger::_renderTileMap()
	{
		if (_tileNRow <= 0 || _tileNCol <= 0 || _tileStatuses.empty()) {
			return;
		}

		const float maxW = 400.f;
		const float maxH = 150.f;
		float availW = std::min(ImGui::GetContentRegionAvail().x, maxW);
		float cellSize = std::max(2.f, std::min(availW / _tileNCol, maxH / _tileNRow));
		float gridW = cellSize * _tileNCol;
		float gridH = cellSize * _tileNRow;

		ImDrawList* draw = ImGui::GetWindowDrawList();
		ImVec2 origin = ImGui::GetCursorScreenPos();

		for (int row = 0; row < _tileNRow; ++row) {
			for (int col = 0; col < _tileNCol; ++col) {
				size_t idx = static_cast<size_t>(row) * _tileNCol + col;
				ImU32 color;
				switch (_tileStatuses[idx]) {
				case TileStatus::Pending:    color = IM_COL32(120, 120, 120, 255); break;
				case TileStatus::Processing: color = IM_COL32(255, 200,   0, 255); break;
				case TileStatus::Complete:   color = IM_COL32(  0, 200,  80, 255); break;
				case TileStatus::NoData:     color = IM_COL32( 60,  80, 120, 255); break;
				case TileStatus::Failed:     color = IM_COL32(220,  40,  40, 255); break;
				default:                     color = IM_COL32( 40,  40,  40, 255); break; // Unknown
				}
				ImVec2 tl{ origin.x + col * cellSize, origin.y + row * cellSize };
				ImVec2 br{ tl.x + cellSize - 1.f, tl.y + cellSize - 1.f };
				draw->AddRectFilled(tl, br, color);
			}
		}

		// Advance cursor past the drawn grid
		ImGui::Dummy(ImVec2(gridW, gridH));

		// Legend
		auto legendEntry = [&](ImU32 color, const char* label) {
			ImVec2 pos = ImGui::GetCursorScreenPos();
			draw->AddRectFilled(pos, ImVec2(pos.x + 12.f, pos.y + 12.f), color);
			ImGui::Dummy(ImVec2(14.f, 12.f));
			ImGui::SameLine();
			ImGui::Text(label);
			ImGui::SameLine(0.f, 16.f);
		};
		legendEntry(IM_COL32(120, 120, 120, 255), "Pending");
		legendEntry(IM_COL32(255, 200,   0, 255), "Processing");
		legendEntry(IM_COL32(  0, 200,  80, 255), "Complete");
		legendEntry(IM_COL32( 60,  80, 120, 255), "No Data");
		legendEntry(IM_COL32(220,  40,  40, 255), "Failed");
		ImGui::NewLine();
	}

	void LazuliLogger::Message::render()
	{
		// Make the InputText visually seamless with surrounding text
		ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
		ImGui::PushID(this);

		switch (type) {
		case Type::Warning:
			ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 0, 0, 255));
			ImGui::Text("Warning!");
			ImGui::PopStyleColor();
			ImGui::SameLine();
			break;
		case Type::Error:
			ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 0, 0, 255));
			ImGui::Text("Error!");
			ImGui::PopStyleColor();
			ImGui::SameLine();
			break;
		default:
			break;
		}

		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
		ImGui::InputText("##msg", const_cast<char*>(msg.c_str()), msg.size() + 1,
			ImGuiInputTextFlags_ReadOnly);

		ImGui::PopID();
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor(); // FrameBg
	}
}