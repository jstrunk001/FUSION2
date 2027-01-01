#include"param_pch.hpp"
#include"PipelineTab.hpp"
#include"RecentDirs.hpp"
#include"../imgui/imgui_stdlib.h"

#include<algorithm>
#include<array>
#include<cmath>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include<windows.h>
#include<shellapi.h>

namespace lazuli {

	namespace {
		//the same colors as the tiles on the Map tab
		ImU32 statusColor(RunTileStatus status) {
			switch (status) {
			case RunTileStatus::running: return IM_COL32(255, 200, 0, 200);
			case RunTileStatus::done: return IM_COL32(0, 200, 80, 200);
			case RunTileStatus::noData: return IM_COL32(60, 80, 120, 200);
			case RunTileStatus::failed: return IM_COL32(220, 40, 40, 200);
			default: return IM_COL32(120, 120, 120, 200);
			}
		}

		const ImVec4 problemColor{ 1.0f, 0.55f, 0.45f, 1.0f };
		const ImVec4 warningColor{ 1.0f, 0.85f, 0.4f, 1.0f };

		void wrappedText(const std::string& text) {
			ImGui::PushTextWrapPos(0.f);
			ImGui::TextUnformatted(text.c_str());
			ImGui::PopTextWrapPos();
		}

		void coloredText(const ImVec4& color, const std::string& text) {
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			wrappedText(text);
			ImGui::PopStyleColor();
		}

		void tooltip(const std::string& text) {
			ImGui::BeginTooltip();
			ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.f);
			ImGui::TextUnformatted(text.c_str());
			ImGui::PopTextWrapPos();
			ImGui::EndTooltip();
		}

		void helpMarker(const std::string& text) {
			ImGui::SameLine();
			ImGui::TextDisabled("(?)");
			if (ImGui::IsItemHovered()) {
				tooltip(text);
			}
		}

		//a button that says why it cannot be used when the pointer is over it
		bool actionButton(const char* label, const std::string& whyNot, const char* help) {
			ImGui::BeginDisabled(whyNot.size() > 0);
			bool pressed = ImGui::Button(label);
			ImGui::EndDisabled();
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
				tooltip(whyNot.size() ? whyNot : help);
			}
			return pressed;
		}

		void openWithWindows(const std::filesystem::path& path) {
			ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		}

		std::string withCommas(size_t n) {
			std::string s = std::to_string(n);
			for (int i = (int)s.size() - 3; i > 0; i -= 3) {
				s.insert(i, ",");
			}
			return s;
		}

		std::string onOneLine(std::string text) {
			std::replace(text.begin(), text.end(), '\n', ' ');
			std::replace(text.begin(), text.end(), '\r', ' ');
			return text;
		}

		constexpr float labelWidth = 165.f;
		constexpr float helpWidth = 24.f;

		void startRow(const char* label) {
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(label);
			ImGui::SameLine(labelWidth);
			ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - helpWidth);
		}
	}

	PipelineTab::PipelineTab(const std::filesystem::path& programFolder)
		: _settingsFile(programFolder / "lazulipipeline.ini"), _session(programFolder)
	{
	}

	void PipelineTab::_startUp()
	{
		_started = true;
		_session.loadSettings(_settingsFile);

		//For screenshots and testing: opens this tab on a run folder without any clicks.
		std::vector<wchar_t> folder(32768);
		DWORD size = GetEnvironmentVariableW(L"LAZULI_PIPELINE_RUN_FOLDER", folder.data(), (DWORD)folder.size());
		if (size > 0 && size < folder.size()) {
			_session.open(std::filesystem::path(std::wstring(folder.data(), size)));
			_selectTab = true;
		}
	}

	void PipelineTab::renderTabItem()
	{
		if (!_started) {
			_startUp();
		}
		_session.update(ImGui::GetIO().WantTextInput);

		if (!ImGui::BeginTabItem("FUSION2 Pipeline", nullptr, _selectTab ? ImGuiTabItemFlags_SetSelected : 0)) {
			return;
		}
		_selectTab = false;

		const float settingsWidth = std::clamp(ImGui::GetContentRegionAvail().x * 0.38f, 340.f, 460.f);
		ImGui::BeginChild("##pipelinesettings", ImVec2(settingsWidth, 0), true);
		ImGui::BeginDisabled(_session.isRunning());
		_renderSettings();
		ImGui::EndDisabled();
		ImGui::EndChild();

		ImGui::SameLine();
		ImGui::BeginChild("##pipelinerun", ImVec2(0, 0), false);
		_renderButtons();
		_renderConfirmations();
		_renderStatus();
		const float detailsHeight = std::clamp(ImGui::GetContentRegionAvail().y * 0.34f, 130.f, 300.f);
		_renderMap(ImGui::GetContentRegionAvail().y - detailsHeight);
		_renderDetails();
		ImGui::EndChild();

		ImGui::EndTabItem();
	}

	//---- settings ----

	void PipelineTab::_renderSettings()
	{
		_renderTools();
		if (ImGui::CollapsingHeader("Data", ImGuiTreeNodeFlags_DefaultOpen)) {
			_renderData();
		}
		if (ImGui::CollapsingHeader("Stages", ImGuiTreeNodeFlags_DefaultOpen)) {
			_renderStages();
		}
		if (ImGui::CollapsingHeader("Stage options", ImGuiTreeNodeFlags_DefaultOpen)) {
			std::vector<PipelineOptionSpec> options = activeStageOptions(_session.settings.stages);
			if (options.empty()) {
				ImGui::TextDisabled("The chosen stages have no options.");
			}
			_renderOptions(options);
		}
		if (ImGui::CollapsingHeader("Tiles and computer", ImGuiTreeNodeFlags_DefaultOpen)) {
			_renderTiles();
		}
		if (ImGui::CollapsingHeader("Area, coordinate systems, and more")) {
			_renderOptions(pipelineRunOptions());
			_folderInput("Processing folder", _session.settings.processingFolder, "pipeline-processing",
				"Where unfinished work and progress files go. Empty uses _processing inside the output folder.");
		}
		ImGui::Separator();
		_renderSettingsFile();
	}

	void PipelineTab::_folderInput(const char* label, std::string& value, const char* recentName, const char* help)
	{
		ImGui::PushID(label);
		ImGui::TextUnformatted(label);
		helpMarker(help);
		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 70.f);
		ImGui::InputText("##path", &value);
		if (value.size() && ImGui::IsItemHovered()) {
			tooltip(value);
		}
		ImGui::SameLine();
		if (ImGui::Button("Browse")) {
			NFD::UniquePathU8 picked;
			std::string start = RecentDirs::get(recentName);
			if (NFD::PickFolder(picked, start.empty() ? nullptr : start.c_str()) == NFD_OKAY) {
				value = picked.get();
				RecentDirs::set(recentName, value);
			}
		}
		ImGui::PopID();
	}

	void PipelineTab::_renderTools()
	{
		const PipelineTools& tools = _session.tools();
		if (_session.usesOwnToolsFolder()) {
			ImGui::TextUnformatted("FUSION2 tools: in the same folder as Lazuli");
		}
		else {
			_folderInput("FUSION2 tools folder", _session.settings.toolsFolder, "pipeline-tools",
				"The folder that holds pipeline.exe and the other FUSION2 programs.");
		}
		if (!tools.found) {
			coloredText(problemColor, _session.settings.toolsFolder.empty() ? "Choose the folder that holds pipeline.exe." :
				"There is no pipeline.exe in this folder.");
		}
		else {
			ImGui::TextDisabled("%s", tools.version.empty() ? "Version not stated in the folder" : ("Version " + tools.version).c_str());
		}
	}

	void PipelineTab::_renderData()
	{
		PipelineSettings& s = _session.settings;
		_folderInput("Input folder", s.input, "pipeline-input", "A folder of LAS or LAZ files, or of rasters for a chain that starts from a raster. "
			"The path of a single file can be typed in.");
		_folderInput("Output folder", s.output, "pipeline-output", "Results go here. A run that is already in the folder is shown on the right.");

		ImGui::PushID("ground");
		ImGui::TextUnformatted("Ground model");
		helpMarker("An elevation raster, or a folder of them. Leave it empty when the chain has a ground model stage.");
		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 110.f);
		ImGui::InputText("##path", &s.ground);
		if (s.ground.size() && ImGui::IsItemHovered()) {
			tooltip(s.ground);
		}
		NFD::UniquePathU8 picked;
		std::string start = RecentDirs::get("pipeline-ground");
		const char* startFolder = start.empty() ? nullptr : start.c_str();
		ImGui::SameLine();
		if (ImGui::Button("File") && NFD::OpenDialog(picked, nullptr, 0, startFolder) == NFD_OKAY) {
			s.ground = picked.get();
			RecentDirs::set("pipeline-ground", pathToUtf8(pathFromUtf8(s.ground).parent_path()));
		}
		ImGui::SameLine();
		if (ImGui::Button("Folder") && NFD::PickFolder(picked, startFolder) == NFD_OKAY) {
			s.ground = picked.get();
			RecentDirs::set("pipeline-ground", s.ground);
		}
		ImGui::PopID();
	}

	void PipelineTab::_renderTiles()
	{
		PipelineSettings& s = _session.settings;
		startRow("Tile width");
		ImGui::InputText("##tilewidth", &s.tileWidth);
		helpMarker("In the horizontal units of the data. A whole number of cells keeps cells lined up between tiles.");
		startRow("Tile height");
		ImGui::InputText("##tileheight", &s.tileHeight);
		helpMarker("In the horizontal units of the data.");
		startRow("Buffer");
		ImGui::InputText("##buffer", &s.buffer);
		helpMarker("Extra width read around each tile, so results at tile edges match. Make it wider than the largest tree crown.");
		startRow("Tiles at once");
		ImGui::InputText("##threads", &s.threads);
		helpMarker("How many tiles are processed at the same time. Each uses one processor core and its own memory.");
	}

	void PipelineTab::_renderStages()
	{
		std::vector<std::string>& stages = _session.settings.stages;
		int moveFrom = -1, moveTo = -1, removeAt = -1;
		for (int i = 0; i < (int)stages.size(); ++i) {
			ImGui::PushID(i);
			const PipelineStageSpec* spec = findPipelineStage(stages[i]);
			ImGui::BeginDisabled(i == 0);
			if (ImGui::ArrowButton("##up", ImGuiDir_Up)) {
				moveFrom = i;
				moveTo = i - 1;
			}
			ImGui::EndDisabled();
			ImGui::SameLine(0, 2);
			ImGui::BeginDisabled(i + 1 == (int)stages.size());
			if (ImGui::ArrowButton("##down", ImGuiDir_Down)) {
				moveFrom = i;
				moveTo = i + 1;
			}
			ImGui::EndDisabled();
			ImGui::SameLine(0, 2);
			if (ImGui::Button("X")) {
				removeAt = i;
			}
			if (ImGui::IsItemHovered()) {
				tooltip("Remove this stage");
			}
			ImGui::SameLine();
			ImGui::Text("%d. %s", i + 1, spec ? spec->label.c_str() : stages[i].c_str());
			if (spec && ImGui::IsItemHovered()) {
				tooltip(spec->help + "\n\nProgram: " + spec->name);
			}
			ImGui::PopID();
		}
		if (moveFrom >= 0) {
			std::swap(stages[moveFrom], stages[moveTo]);
		}
		if (removeAt >= 0) {
			stages.erase(stages.begin() + removeAt);
		}

		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - helpWidth);
		if (ImGui::BeginCombo("##addstage", "Add a stage...", ImGuiComboFlags_HeightLarge)) {
			for (const PipelineStageSpec& spec : pipelineStages()) {
				if (std::find(stages.begin(), stages.end(), spec.name) != stages.end()) {
					continue;
				}
				if (ImGui::Selectable((spec.label + "  (" + spec.name + ")").c_str())) {
					stages.push_back(spec.name);
				}
				if (ImGui::IsItemHovered()) {
					tooltip(spec.help);
				}
			}
			ImGui::EndCombo();
		}
		helpMarker("Stages run in this order on each tile. A stage that reads a raster uses the most recent raster made before it.");
	}

	void PipelineTab::_renderOptions(const std::vector<PipelineOptionSpec>& options)
	{
		std::map<std::string, std::string>& values = _session.settings.options;
		for (const PipelineOptionSpec& option : options) {
			ImGui::PushID(option.name.c_str());
			const std::string standard = describeOptionDefault(option.name, _session.settings.stages);
			std::string value = values.contains(option.name) ? values[option.name] : "";
			bool changed = false;
			if (option.kind == PipelineOptionKind::flag) {
				bool on = value == "true";
				changed = ImGui::Checkbox(option.label.c_str(), &on);
				value = on ? "true" : "";
			}
			else if (option.kind == PipelineOptionKind::choice) {
				startRow(option.label.c_str());
				const std::string notSet = standard.empty() ? "(not set)" : standard;
				if (ImGui::BeginCombo("##value", value.empty() ? notSet.c_str() : value.c_str())) {
					if (ImGui::Selectable((notSet + "##notset").c_str(), value.empty())) {
						value.clear();
						changed = true;
					}
					for (const std::string& choice : option.choices) {
						if (ImGui::Selectable(choice.c_str(), value == choice)) {
							value = choice;
							changed = true;
						}
					}
					ImGui::EndCombo();
				}
			}
			else {
				startRow(option.label.c_str());
				changed = ImGui::InputTextWithHint("##value", standard.c_str(), &value);
			}
			helpMarker(option.help + "\n\nOption: /" + option.name + (standard.size() ? "\nWhen empty: " + standard : ""));
			if (changed) {
				if (value.empty()) {
					values.erase(option.name);
				}
				else {
					values[option.name] = value;
				}
			}
			ImGui::PopID();
		}
	}

	void PipelineTab::_renderSettingsFile()
	{
		static const nfdu8filteritem_t filter{ "Pipeline settings", "ini" };
		std::string start = RecentDirs::get("pipeline-settings");
		const char* startFolder = start.empty() ? nullptr : start.c_str();
		NFD::UniquePathU8 picked;
		if (ImGui::Button("Load settings") && NFD::OpenDialog(picked, &filter, 1, startFolder) == NFD_OKAY) {
			std::filesystem::path file = pathFromUtf8(picked.get());
			_settingsFileProblem = _session.loadSettings(file) ? "" : "The settings file could not be read.";
			RecentDirs::set("pipeline-settings", pathToUtf8(file.parent_path()));
		}
		ImGui::SameLine();
		if (ImGui::Button("Save settings") && NFD::SaveDialog(picked, &filter, 1, startFolder, "pipeline.ini") == NFD_OKAY) {
			std::filesystem::path file = pathFromUtf8(picked.get());
			_settingsFileProblem = _session.saveSettings(file) ? "" : "The settings file could not be written.";
			RecentDirs::set("pipeline-settings", pathToUtf8(file.parent_path()));
		}
		if (_settingsFileProblem.size()) {
			coloredText(problemColor, _settingsFileProblem);
		}
		const std::vector<std::string>& extra = _session.settings.extraArguments;
		if (extra.size()) {
			std::string text = "Also passed on, from the opened run:";
			for (const std::string& argument : extra) {
				text += " " + argument;
			}
			wrappedText(text);
			if (ImGui::SmallButton("Remove these")) {
				_session.settings.extraArguments.clear();
			}
		}
	}

	//---- running ----

	void PipelineTab::_launch(PipelineAction action, bool confirmedOtherComputer)
	{
		if (_session.launch(action, confirmedOtherComputer)) {
			//kept for the next start of Lazuli
			_session.saveSettings(_settingsFile);
		}
	}

	void PipelineTab::_launchOrAsk(PipelineAction action)
	{
		if (_session.needsOtherComputerConfirmation()) {
			_pendingAction = action;
			ImGui::OpenPopup("Run on another computer");
		}
		else {
			_launch(action, false);
		}
	}

	void PipelineTab::_renderButtons()
	{
		//goes to the next line when the button would not fit
		auto next = [](const char* label) {
			ImGui::SameLine();
			if (ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(label).x + 2 * ImGui::GetStyle().FramePadding.x) {
				ImGui::NewLine();
			}
		};
		const bool resume = _session.hasRun();
		if (actionButton("Preview tiles", _session.whyNot(PipelineAction::plan), "Work out the tiles and show them on the map, without processing.")) {
			_launchOrAsk(PipelineAction::plan);
		}
		next("Resume");
		if (actionButton(resume ? "Resume" : "Start", _session.whyNot(PipelineAction::run),
			resume ? "Process the tiles that are not finished. Finished tiles are kept." : "Start processing. The run continues if Lazuli is closed.")) {
			_launchOrAsk(PipelineAction::run);
		}
		next("Retry failed");
		if (actionButton("Retry failed", _session.whyNot(PipelineAction::retryFailed), "Process only the tiles that failed.")) {
			_launchOrAsk(PipelineAction::retryFailed);
		}
		next("Stop");
		if (actionButton("Stop", _session.whyNotStop(), "Finish the tiles in progress and then stop. Resume continues later.")) {
			_session.stop();
		}
		next("Force stop...");
		if (actionButton("Force stop...", _session.canForceStop() ? "" : "Only a run started from this window can be ended by force.",
			"End the run now. Tiles in progress are lost.")) {
			ImGui::OpenPopup("Force stop");
		}
		next("Rebuild...");
		if (actionButton("Rebuild...", _session.whyNot(PipelineAction::rebuild), "Start over and redo every tile.")) {
			ImGui::OpenPopup("Rebuild");
		}
		next("Open existing run...");
		if (ImGui::Button("Open existing run...")) {
			NFD::UniquePathU8 picked;
			std::string start = RecentDirs::get("pipeline-output");
			if (NFD::PickFolder(picked, start.empty() ? nullptr : start.c_str()) == NFD_OKAY) {
				_session.open(pathFromUtf8(picked.get()));
			}
		}
		if (ImGui::IsItemHovered()) {
			tooltip("Watch or resume a run that was started elsewhere, such as from a script. Pick its output folder.");
		}
	}

	void PipelineTab::_renderConfirmations()
	{
		auto ask = [](const char* title, const std::string& question, const char* yes) {
			bool confirmed = false;
			ImGui::SetNextWindowSize(ImVec2(460, 0));
			if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoResize)) {
				wrappedText(question);
				ImGui::Spacing();
				if (ImGui::Button(yes)) {
					confirmed = true;
					ImGui::CloseCurrentPopup();
				}
				ImGui::SameLine();
				if (ImGui::Button("Cancel")) {
					ImGui::CloseCurrentPopup();
				}
				ImGui::EndPopup();
			}
			return confirmed;
		};
		auto run = _session.snapshot();
		size_t finished = run ? run->counts.done + run->counts.noData : 0;
		if (ask("Rebuild", "Every tile will be processed again, including " + withCommas(finished) +
			" that are finished. Results in the output folder will be replaced. To continue an unfinished run, use Resume instead.", "Redo everything")) {
			_launchOrAsk(PipelineAction::rebuild);
		}
		if (ask("Force stop", "The run and the programs it started will be ended now. Tiles in progress are lost, and finished tiles are kept. "
			"Stop is gentler: it lets the tiles in progress finish.", "End it now")) {
			_session.forceStop();
		}
		if (ask("Run on another computer", "This folder was last in use by " + (run ? run->info.computer : std::string()) +
			", and Lazuli cannot tell whether that run has ended. Two runs in one folder would spoil each other's results. "
			"Continue only if you know it has ended.", "It has ended, continue")) {
			_launch(_pendingAction, true);
		}
	}

	void PipelineTab::_renderStatus()
	{
		auto run = _session.snapshot();

		//1. what is going on
		const bool isProblem = run && (run->cannotRead.size() || run->processStatus == RunProcessStatus::crashed);
		if (isProblem) {
			coloredText(problemColor, _session.statusText());
		}
		else {
			wrappedText(_session.statusText());
		}
		const PipelineExitMessage& message = _session.message();
		if (message.isProblem) {
			coloredText(problemColor, message.text);
		}
		else if (message.text.size()) {
			wrappedText(message.text);
		}

		//2. problems with the settings, unless a run is only being watched
		if (!_session.isRunning() && !isProblem && !_session.isWatchOnly()) {
			for (const std::string& error : _session.problems().errors) {
				coloredText(problemColor, error);
			}
			for (const std::string& warning : _session.problems().warnings) {
				coloredText(warningColor, warning);
			}
		}
		if (!run) {
			return;
		}
		for (const std::string& note : run->notes) {
			coloredText(warningColor, note);
		}
		if (!run->counts.total) {
			return;
		}

		//3. progress, and the legend of the map with the number of tiles of each color
		const RunCounts& counts = run->counts;
		char text[96];
		//rounded down, so that 100% means that nothing is left
		snprintf(text, sizeof(text), "%.1f%%  (%s of %s tiles)", std::floor(run->percentDone * 10.) / 10.,
			withCommas(counts.done + counts.noData).c_str(), withCommas(counts.total).c_str());
		//dark enough for the text to be read on top of it
		ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.1f, 0.5f, 0.27f, 1.f));
		ImGui::ProgressBar((float)(run->percentDone / 100.), ImVec2(-1, 0), text);
		ImGui::PopStyleColor();

		auto legend = [&](RunTileStatus status, size_t count) {
			ImVec2 at = ImGui::GetCursorScreenPos();
			const float size = ImGui::GetTextLineHeight() * 0.7f;
			const float drop = (ImGui::GetTextLineHeight() - size) / 2;
			ImGui::GetWindowDrawList()->AddRectFilled({ at.x, at.y + drop }, { at.x + size, at.y + drop + size }, statusColor(status));
			ImGui::Dummy({ size, size });
			ImGui::SameLine(0, 5);
			ImGui::Text("%s %s", runTileStatusName(status), withCommas(count).c_str());
			ImGui::SameLine(0, 14);
		};
		legend(RunTileStatus::done, counts.done);
		legend(RunTileStatus::running, counts.running);
		legend(RunTileStatus::pending, counts.pending);
		legend(RunTileStatus::noData, counts.noData);
		legend(RunTileStatus::failed, counts.failed);
		if (ImGui::SmallButton("Fit map")) {
			_keepFitted = true;
		}
	}

	std::filesystem::path PipelineTab::_tileLog(const RunSnapshot& run, size_t tile) const
	{
		return run.folder / pathFromUtf8((*run.tiles)[tile].name) / "log.txt";
	}

	void PipelineTab::_renderMap(float height)
	{
		const ImVec2 size{ ImGui::GetContentRegionAvail().x, height - ImGui::GetStyle().ItemSpacing.y };
		if (size.x < 20.f || size.y < 20.f) {
			return;
		}
		const ImVec2 corner = ImGui::GetCursorScreenPos();
		const ImVec2 end{ corner.x + size.x, corner.y + size.y };
		ImGui::InvisibleButton("##pipelinemap", size);
		const bool hovered = ImGui::IsItemHovered();
		const bool active = ImGui::IsItemActive();
		ImDrawList* draw = ImGui::GetWindowDrawList();
		draw->AddRectFilled(corner, end, IM_COL32(30, 30, 30, 255));

		auto run = _session.snapshot();
		if (!run || !run->tiles || run->tiles->empty()) {
			const char* text = run && run->cannotRead.size() ? "No tiles to show." : "The tiles appear here after Preview tiles or Start.";
			ImVec2 textSize = ImGui::CalcTextSize(text);
			draw->AddText({ corner.x + (size.x - textSize.x) / 2, corner.y + (size.y - textSize.y) / 2 }, IM_COL32(170, 170, 170, 255), text);
			return;
		}
		const std::vector<RunTileLayout>& tiles = *run->tiles;

		//1. a new set of tiles: find its extent and fit the view to it
		if (_mapTiles != run->tiles) {
			_mapTiles = run->tiles;
			_keepFitted = true;
			_selectedTile = -1;
			_hasExtent = false;
			for (const RunTileLayout& tile : tiles) {
				if (!tile.hasExtent) {
					continue;
				}
				_minX = _hasExtent ? std::min(_minX, tile.minX) : tile.minX;
				_minY = _hasExtent ? std::min(_minY, tile.minY) : tile.minY;
				_maxX = _hasExtent ? std::max(_maxX, tile.maxX) : tile.maxX;
				_maxY = _hasExtent ? std::max(_maxY, tile.maxY) : tile.maxY;
				_hasExtent = true;
			}
		}
		if (!_hasExtent || _maxX <= _minX || _maxY <= _minY) {
			return;
		}
		const double fitScale = 0.95 * std::min(size.x / (_maxX - _minX), size.y / (_maxY - _minY));
		if (_keepFitted) {
			_scale = fitScale;
			_centerX = (_minX + _maxX) / 2;
			_centerY = (_minY + _maxY) / 2;
		}

		//2. drag to pan, wheel to zoom around the pointer
		const ImGuiIO& io = ImGui::GetIO();
		const double middleX = corner.x + size.x / 2., middleY = corner.y + size.y / 2.;
		if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.f)) {
			_keepFitted = false;
			_centerX -= io.MouseDelta.x / _scale;
			_centerY += io.MouseDelta.y / _scale;
		}
		if (hovered && io.MouseWheel != 0.f) {
			_keepFitted = false;
			const double x = _centerX + (io.MousePos.x - middleX) / _scale;
			const double y = _centerY - (io.MousePos.y - middleY) / _scale;
			_scale = std::clamp(_scale * std::pow(1.15, io.MouseWheel), fitScale * 0.2, fitScale * 1e5);
			_centerX = x - (io.MousePos.x - middleX) / _scale;
			_centerY = y + (io.MousePos.y - middleY) / _scale;
		}

		//3. the tiles in view
		const double viewMinX = _centerX - size.x / 2. / _scale, viewMaxX = _centerX + size.x / 2. / _scale;
		const double viewMinY = _centerY - size.y / 2. / _scale, viewMaxY = _centerY + size.y / 2. / _scale;
		auto toScreenX = [&](double x) { return (float)(middleX + (x - _centerX) * _scale); };
		auto toScreenY = [&](double y) { return (float)(middleY - (y - _centerY) * _scale); };
		std::vector<uint32_t> visible;
		for (size_t i = 0; i < tiles.size(); ++i) {
			const RunTileLayout& t = tiles[i];
			if (t.hasExtent && t.maxX > viewMinX && t.minX < viewMaxX && t.maxY > viewMinY && t.minY < viewMaxY) {
				visible.push_back((uint32_t)i);
			}
		}

		draw->PushClipRect(corner, end, true);
		constexpr size_t mostRectangles = 6000;
		if (visible.size() <= mostRectangles) {
			for (uint32_t i : visible) {
				const RunTileLayout& t = tiles[i];
				const ImVec2 topLeft{ toScreenX(t.minX), toScreenY(t.maxY) };
				const ImVec2 bottomRight{ toScreenX(t.maxX), toScreenY(t.minY) };
				const RunTileStatus status = run->details[i].status;
				draw->AddRectFilled(topLeft, bottomRight, statusColor(status));
				if (bottomRight.x - topLeft.x > 4.f) {
					draw->AddRect(topLeft, bottomRight, IM_COL32(0, 0, 0, 90));
				}
				//a cross as well as a color, for readers who cannot tell red from green
				if (status == RunTileStatus::failed && bottomRight.x - topLeft.x > 8.f) {
					draw->AddLine(topLeft, bottomRight, IM_COL32(255, 255, 255, 200), 1.5f);
					draw->AddLine({ topLeft.x, bottomRight.y }, { bottomRight.x, topLeft.y }, IM_COL32(255, 255, 255, 200), 1.5f);
				}
			}
		}
		else {
			//Too many tiles to draw one by one. Each small square shows a failed or running tile when it holds one,
			//and otherwise what most of its tiles are.
			constexpr float square = 5.f;
			const int columns = (int)(size.x / square) + 1, rows = (int)(size.y / square) + 1;
			std::vector<std::array<uint32_t, 5>> squares((size_t)columns * rows);
			for (uint32_t i : visible) {
				const RunTileLayout& t = tiles[i];
				const int c0 = std::clamp((int)((toScreenX(t.minX) - corner.x) / square + 0.01f), 0, columns - 1);
				const int c1 = std::clamp((int)((toScreenX(t.maxX) - corner.x) / square - 0.01f), c0, columns - 1);
				const int r0 = std::clamp((int)((toScreenY(t.maxY) - corner.y) / square + 0.01f), 0, rows - 1);
				const int r1 = std::clamp((int)((toScreenY(t.minY) - corner.y) / square - 0.01f), r0, rows - 1);
				for (int r = r0; r <= r1; ++r) {
					for (int c = c0; c <= c1; ++c) {
						squares[(size_t)r * columns + c][(size_t)run->details[i].status]++;
					}
				}
			}
			for (int r = 0; r < rows; ++r) {
				for (int c = 0; c < columns; ++c) {
					const std::array<uint32_t, 5>& n = squares[(size_t)r * columns + c];
					const size_t most = std::max_element(n.begin(), n.end()) - n.begin();
					if (n[most] == 0) {
						continue;
					}
					const RunTileStatus status = n[(size_t)RunTileStatus::failed] ? RunTileStatus::failed :
						n[(size_t)RunTileStatus::running] ? RunTileStatus::running : (RunTileStatus)most;
					const ImVec2 at{ corner.x + c * square, corner.y + r * square };
					draw->AddRectFilled(at, { at.x + square, at.y + square }, statusColor(status));
				}
			}
		}
		if (_selectedTile >= 0 && _selectedTile < (int)tiles.size()) {
			const RunTileLayout& t = tiles[_selectedTile];
			draw->AddRect({ toScreenX(t.minX) - 2, toScreenY(t.maxY) - 2 }, { toScreenX(t.maxX) + 2, toScreenY(t.minY) + 2 },
				IM_COL32(255, 255, 255, 255), 0.f, 0, 2.f);
		}
		draw->PopClipRect();

		//4. details of the tile under the pointer
		if (hovered && !ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.f)) {
			const double x = _centerX + (io.MousePos.x - middleX) / _scale;
			const double y = _centerY - (io.MousePos.y - middleY) / _scale;
			for (uint32_t i : visible) {
				const RunTileLayout& t = tiles[i];
				if (x < t.minX || x >= t.maxX || y < t.minY || y >= t.maxY) {
					continue;
				}
				const RunTileDetail& detail = run->details[i];
				std::string text = t.name + "\nStatus: " + runTileStatusName(detail.status);
				if (detail.stage >= 0) {
					text += "\nStage: " + run->stageNames[detail.stage];
				}
				if (detail.message.size()) {
					text += "\n" + detail.message;
				}
				if (detail.stage >= 0) {
					text += "\nLog: " + pathToUtf8(_tileLog(*run, i));
				}
				tooltip(text);
				break;
			}
		}
	}

	//---- lists under the map ----

	void PipelineTab::_renderDetails()
	{
		auto run = _session.snapshot();
		if (!run) {
			//the same tabs are there before the folder has been read, so the first one is the one that opens
			run = std::make_shared<const RunSnapshot>();
		}
		if (!ImGui::BeginTabBar("##pipelinedetails")) {
			return;
		}
		std::string failed = "Failed tiles (" + withCommas(run->failedTiles.size()) + ")###failed";
		if (ImGui::BeginTabItem(failed.c_str())) {
			_renderFailedTiles(*run);
			ImGui::EndTabItem();
		}
		std::string damaged = "Damaged input (" + withCommas(run->badInputFiles.size()) + ")###damaged";
		if (ImGui::BeginTabItem(damaged.c_str())) {
			_renderInputFiles(*run);
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem("Log")) {
			_renderLog();
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem("Command")) {
			_renderCommand();
			ImGui::EndTabItem();
		}
		ImGui::EndTabBar();
	}

	void PipelineTab::_renderFailedTiles(const RunSnapshot& run)
	{
		if (run.failedTiles.empty()) {
			ImGui::TextDisabled("No failed tiles.");
			return;
		}
		constexpr ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable;
		if (!ImGui::BeginTable("##failedtiles", 4, flags, ImGui::GetContentRegionAvail())) {
			return;
		}
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("Tile", ImGuiTableColumnFlags_WidthFixed, 110);
		ImGui::TableSetupColumn("Stage", ImGuiTableColumnFlags_WidthFixed, 110);
		ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Log", ImGuiTableColumnFlags_WidthFixed, 45);
		ImGui::TableHeadersRow();
		ImGuiListClipper clipper;
		clipper.Begin((int)run.failedTiles.size());
		while (clipper.Step()) {
			for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
				const uint32_t i = run.failedTiles[row];
				const RunTileLayout& tile = (*run.tiles)[i];
				const RunTileDetail& detail = run.details[i];
				ImGui::PushID((int)i);
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				if (ImGui::Selectable(tile.name.c_str(), _selectedTile == (int)i) && tile.hasExtent) {
					_selectedTile = (int)i;
					_keepFitted = false;
					_centerX = (tile.minX + tile.maxX) / 2;
					_centerY = (tile.minY + tile.maxY) / 2;
				}
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(detail.stage >= 0 ? run.stageNames[detail.stage].c_str() : "");
				ImGui::TableNextColumn();
				//one line per row, because the list needs rows of equal height
				std::string message = detail.message.empty() ? "Exit code " + std::to_string(detail.exitCode) : onOneLine(detail.message);
				ImGui::TextUnformatted(message.c_str());
				if (ImGui::IsItemHovered()) {
					tooltip(message);
				}
				ImGui::TableNextColumn();
				if (ImGui::SmallButton("Open")) {
					openWithWindows(_tileLog(run, i));
				}
				ImGui::PopID();
			}
		}
		ImGui::EndTable();
	}

	void PipelineTab::_renderInputFiles(const RunSnapshot& run)
	{
		if (run.badInputFiles.empty()) {
			ImGui::TextDisabled("No damaged files among the %s read so far.", withCommas(run.inputFilesRead).c_str());
			return;
		}
		constexpr ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable;
		if (!ImGui::BeginTable("##inputfiles", 4, flags, ImGui::GetContentRegionAvail())) {
			return;
		}
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch, 1.2f);
		ImGui::TableSetupColumn("Problem", ImGuiTableColumnFlags_WidthFixed, 80);
		ImGui::TableSetupColumn("Points read", ImGuiTableColumnFlags_WidthFixed, 150);
		ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch, 1.f);
		ImGui::TableHeadersRow();
		ImGuiListClipper clipper;
		clipper.Begin((int)run.badInputFiles.size());
		while (clipper.Step()) {
			for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
				const RunInputFile& file = run.badInputFiles[row];
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(pathToUtf8(pathFromUtf8(file.path).filename()).c_str());
				if (ImGui::IsItemHovered()) {
					tooltip(file.path);
				}
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(file.status.c_str());
				ImGui::TableNextColumn();
				if (file.pointsExpected >= 0 && file.pointsRead >= 0) {
					ImGui::Text("%s of %s", withCommas((size_t)file.pointsRead).c_str(), withCommas((size_t)file.pointsExpected).c_str());
				}
				ImGui::TableNextColumn();
				std::string message = onOneLine(file.message);
				ImGui::TextUnformatted(message.c_str());
				if (message.size() && ImGui::IsItemHovered()) {
					tooltip(message);
				}
			}
		}
		ImGui::EndTable();
	}

	void PipelineTab::_renderLog()
	{
		const std::filesystem::path file = _session.logFile();
		if (file != _logShown) {
			_logShown = file;
			_logText.clear();
			_logReader = {};
			_logTime = -1000;
		}
		if (!_logReader.busy() && ImGui::GetTime() - _logTime > 2. && !_session.folder().empty()) {
			_logTime = ImGui::GetTime();
			_logReader.start([file]() { return readFileTail(file, 32 * 1024); });
		}
		if (std::optional<std::string> fresh = _logReader.take()) {
			_logText = *fresh;
		}
		if (_logText.empty()) {
			ImGui::TextDisabled("Output of runs started from Lazuli appears here.");
			return;
		}
		ImGui::BeginChild("##pipelinelog", ImGui::GetContentRegionAvail(), false, ImGuiWindowFlags_HorizontalScrollbar);
		const bool atEnd = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 2.f;
		ImGui::TextUnformatted(_logText.c_str(), _logText.c_str() + _logText.size());
		if (atEnd) {
			ImGui::SetScrollHereY(1.f);
		}
		ImGui::EndChild();
	}

	void PipelineTab::_renderCommand()
	{
		const PipelineLaunch launch = pipelineLaunch(_session.tools(), _session.settings, PipelineAction::run);
		const std::string program = pathToUtf8(launch.program);
		const std::string command = windowsCommandLine(program, launch.arguments);
		if (ImGui::Button("Copy for Command Prompt")) {
			ImGui::SetClipboardText(command.c_str());
		}
		ImGui::SameLine();
		if (ImGui::Button("Copy for PowerShell")) {
			ImGui::SetClipboardText(powerShellCommandLine(program, launch.arguments).c_str());
		}
		helpMarker("Start and Resume use this same command. Retry failed adds /retryfailed, and Rebuild adds /rebuild.");
		ImGui::BeginChild("##pipelinecommand", ImGui::GetContentRegionAvail());
		wrappedText(command);
		ImGui::EndChild();
	}
}
