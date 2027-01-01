#pragma once
#ifndef LP_LAZULIGUI_H
#define LP_LAZULIGUI_H

#include"param_pch.hpp"
#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif
#if defined(LAZULI_BUILD_STAMP_FILE)
#include LAZULI_BUILD_STAMP_FILE
#elif __has_include("../build_stamp.hpp")
#include "../build_stamp.hpp"
#endif
#ifndef LAZULI_BUILD_ID
#define LAZULI_BUILD_ID LAZULI_VERSION_STRING
#endif
#include"LazuliParameters.hpp"
#include"AllParameters.hpp"
#include"RecentDirs.hpp"
#include"PipelineTab.hpp"
#include"..\utils\LazuliFonts.hpp"

namespace lazuli {

	template<class RUNNERTYPE>
	class LazuliGui {
	public:
		static LazuliGui<RUNNERTYPE>& singleton();
		void renderFullGui();

		template<class PARAMETER>
		void addModParameter(const std::string& name);

	private:

		LazuliGui();
		LazuliGui(const LazuliGui&) = delete;
		LazuliGui(LazuliGui&&) = delete;

		void _mainTabs();
		void _runTab();
		void _generalOptionsTab();
		void _productsTab();
		void _aoiTab();
		void _renderLogger();
		void _dataIssuesWindow();
		void _modsTab();
		void _mapTab();

		std::unique_ptr<RUNNERTYPE> _runner;
		std::thread _runThread;

		bool _displayDataIssuesWindow = false;

		struct NameAndRenderer {
			std::string name;
			std::function<void(const std::string&)> renderer;
		};
		std::vector<NameAndRenderer> _mods;

		PipelineTab _pipelineTab;
	};

	template<class RUNNERTYPE>
	inline LazuliGui<RUNNERTYPE>& LazuliGui<RUNNERTYPE>::singleton()
	{
		static LazuliGui<RUNNERTYPE> lg;
		return lg;
	}

	template<class RUNNERTYPE>
	inline void LazuliGui<RUNNERTYPE>::renderFullGui()
	{
		//the code in this function is copied mostly unedited from the ImGui glfw examples
		if (!glfwInit()) {
			throw std::runtime_error("GLFW error\n");
		}
		const char* glsl_version = "#version 130";
		glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
		glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
		//glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
		//glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
		GLFWwindow* window = glfwCreateWindow(960, 900, "Lazuli v" LAZULI_BUILD_ID, nullptr, nullptr);
		if (window == nullptr) {
			throw std::runtime_error("GLFW error\n");
		}
#ifdef _WIN32
		{
			HWND hwnd = glfwGetWin32Window(window);
			HICON hIcon = static_cast<HICON>(LoadImage(
				GetModuleHandle(nullptr), "MAINICON", IMAGE_ICON,
				0, 0, LR_DEFAULTSIZE | LR_SHARED));
			if (hIcon) {
				SendMessage(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hIcon));
				SendMessage(hwnd, WM_SETICON, ICON_BIG,   reinterpret_cast<LPARAM>(hIcon));
			}
		}
#endif
		glfwMakeContextCurrent(window);
		glfwSwapInterval(1);
		IMGUI_CHECKVERSION();
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO(); (void)io;
		io.ConfigInputTextCursorBlink = true;
		ImGui::StyleColorsClassic();
		
		ImGuiStyle& style = ImGui::GetStyle();
		style.Colors[ImGuiCol_TabActive] = ImVec4(0.6f, 0.4f, 1.0f, 1.0f);

		LazuliFonts::initFonts();

		ImGui_ImplGlfw_InitForOpenGL(window, true);
		ImGui_ImplOpenGL3_Init(glsl_version);


		ImVec4 clear_color = ImVec4(0.45f, 0.55f, 0.60f, 1.00f);

		while (!glfwWindowShouldClose(window)) {
			glfwPollEvents();

			ImGui_ImplOpenGL3_NewFrame();
			ImGui_ImplGlfw_NewFrame();
			ImGui::NewFrame();

			ImGui::PushFont(LazuliFonts::getRegularFont());

			_mainTabs();

			ImGui::PopFont();

			ImGui::Render();
			int display_w, display_h;
			glfwGetFramebufferSize(window, &display_w, &display_h);
			glViewport(0, 0, display_w, display_h);
			glClearColor(clear_color.x * clear_color.w, clear_color.y * clear_color.w, clear_color.z * clear_color.w, clear_color.w);
			glClear(GL_COLOR_BUFFER_BIT);
			ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

			glfwSwapBuffers(window);
		}

		ImGui_ImplOpenGL3_Shutdown();
		ImGui_ImplGlfw_Shutdown();
		ImGui::DestroyContext();

		glfwDestroyWindow(window);
		glfwTerminate();
	}

	template<class RUNNERTYPE>
	template<class PARAMETER>
	inline void LazuliGui<RUNNERTYPE>::addModParameter(const std::string& name)
	{
		auto renderModTab = [](const std::string& name) {
			if (ImGui::BeginTabItem(name.c_str())) {
				LazuliParameters::singleton().renderGui<PARAMETER>();
				ImGui::EndTabItem();
			}
		};
		_mods.emplace_back(name, std::function(renderModTab));
	}

	template<class RUNNERTYPE>
	inline LazuliGui<RUNNERTYPE>::LazuliGui() : _runner(new RUNNERTYPE())
	{
	}

	template<class RUNNERTYPE>
	inline void LazuliGui<RUNNERTYPE>::_mainTabs()
	{
		constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
			ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(viewport->WorkPos);
		ImGui::SetNextWindowSize(viewport->WorkSize);

		bool isOpen = true;
		ImGui::Begin("Lazuli", &isOpen, flags);


		ImGui::BeginTabBar("MainTabs");
		ParameterManager& pm = parameterManager();
		const bool running = _runner->isRunning();

		if (!running) {
			pm.updateUnits();
			pm.setPrevUnits(pm.outUnits());
			// Cat 22 followup: vert-unit equivalent of setPrevUnits so the
			// NEXT frame's per-parameter updateUnits() can detect a vert-unit
			// change and trigger feet/meter-friendly vertical defaults.
			pm.setPrevVertUnits(pm.vertUnits());
		}
		// While a run is in progress every parameter tab stays visible but its
		// controls are greyed out — _runTab() handles its own BeginDisabled so
		// the logger at the bottom of the Run tab stays readable during a run.
		if (ImGui::BeginTabItem("Run")) {
			_runTab();
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem("Map")) {
			_mapTab();
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem("Las Files")) {
			ImGui::BeginDisabled(running);
			pm.renderGui<LasFileParameter>();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem("Ground Model")) {
			ImGui::BeginDisabled(running);
			pm.renderGui<DemParameter>();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem("Processing Options")) {
			ImGui::BeginDisabled(running);
			_generalOptionsTab();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem("Product Options")) {
			// _productsTab() handles its own BeginDisabled so the sub-tab bar
			// (Point Metrics / CSM / Tree ID / Topo / Fine-Scale Intensity / QA
			// Report / Flightlines) stays clickable during a run — only the
			// parameter content inside each sub-tab is greyed.
			_productsTab();
			ImGui::EndTabItem();
		}
		if (ImGui::BeginTabItem("Area of Interest")) {
			ImGui::BeginDisabled(running);
			_aoiTab();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}
		if (_mods.size() && ImGui::BeginTabItem("Mods")) {
			ImGui::BeginDisabled(running);
			_modsTab();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}

		_pipelineTab.renderTabItem();

		if (running && ImGui::BeginTabItem("Progress")) {
			if (ImGui::Button("Cancel")) {
				_runner->sendAbortSignal();
				LazuliLogger::getLogger().setProgress("Cancelling");
			}
			_renderLogger();
			ImGui::EndTabItem();
		}

		ImGui::EndTabBar();

		ImGui::End();
	}

	template<class RUNNERTYPE>
	inline void LazuliGui<RUNNERTYPE>::_runTab()
	{
        ParameterManager& pm = parameterManager();
		// Grey out all run controls (params + buttons) while a run is in progress;
		// closed by EndDisabled() just before _renderLogger() so the live log
		// stays readable. Pairs with _mainTabs() leaving this tab's contents
		// undisabled at the call site.
		ImGui::BeginDisabled(_runner->isRunning());

		pm.renderGui<NameParameter>();
		pm.renderGui<OutputParameter>();

		static bool s_debugRun = false;
		static int s_debugN = 5;
		static int s_debugW = 5;
		// Seed from parsed ini/CLI on first render so the last-saved values persist
		// across restarts (written by saveRecent() below).
		static bool s_debugSeeded = false;
		if (!s_debugSeeded) {
			s_debugRun = pm.isDebugRun();
			if (pm.debugRunN() > 0) s_debugN = pm.debugRunN();
			if (pm.debugRunW() > 0) s_debugW = pm.debugRunW();
			s_debugSeeded = true;
		}
		ImGui::Checkbox("Debug run", &s_debugRun);
		if (s_debugRun) {
			ImGui::SameLine();
			ImGui::SetNextItemWidth(40);
			ImGui::InputInt("N##debugN", &s_debugN, 0);
			if (s_debugN < 1) s_debugN = 1;
			ImGui::SameLine();
			ImGui::Text("x");
			ImGui::SameLine();
			ImGui::SetNextItemWidth(40);
			ImGui::InputInt("W##debugW", &s_debugW, 0);
			if (s_debugW < 1) s_debugW = 1;
			ImGui::SameLine();
			ImGui::Text("tiles");
		}

		// 18B/C helper — writes all params to lazulirecent.ini beside the exe
		auto saveRecent = [&]() {
			std::filesystem::path recentIni =
				std::filesystem::path(executableFilePath()).parent_path() / "lazulirecent.ini";
			std::ofstream ofs{ recentIni };
			if (ofs) {
				pm.writeOptions(ofs, ParamCategory::data);    ofs << "\n";
				pm.writeOptions(ofs, ParamCategory::process); ofs << "\n";
				pm.writeOptions(ofs, ParamCategory::computer); ofs << "\n";
				// Debug-run settings aren't owned by any Parameter class; emit them
				// directly so they round-trip through lazulirecent.ini.
				ofs << "#Debug-run options\n";
				ofs << "debug-run=" << (s_debugRun ? "1" : "0") << "\n";
				ofs << "debug-n=" << s_debugN << "\n";
				ofs << "debug-w=" << s_debugW << "\n";
			}
		};

		if (ImGui::Button("Start Run")) {
			if (!_runner->isRunning()) {
				pm.setDebugRun(s_debugRun, s_debugN, s_debugW);
				pm.setCheckUnitsMode(false);
				pm.setMapPreviewMode(false);
				saveRecent(); // 18C
				_runner.reset(new RUNNERTYPE()); //just in case
				auto& log = LazuliLogger::getLogger();
				log.reset();
				auto f = [&] {_runner->processFullArea(); };
				_runThread = std::thread(f);
				_runThread.detach();
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Check Vertical Units")) {
			if (!_runner->isRunning()) {
				pm.setDebugRun(s_debugRun, s_debugN, s_debugW);
				pm.setCheckUnitsMode(true);
				pm.setMapPreviewMode(false);
				_runner.reset(new RUNNERTYPE());
				auto& log = LazuliLogger::getLogger();
				log.reset();
				auto f = [&] {_runner->processFullArea(); };
				_runThread = std::thread(f);
				_runThread.detach();
			}
		}

		static const nfdu8filteritem_t iniFileFilter{ "ini files", "ini" };
		ImGui::SameLine();
		static NFD::UniquePathU8 inputIniFile;
		static std::string s_loadParamsLastDir;
		static bool s_loadParamsSeeded = false;
		if (!s_loadParamsSeeded) {
			s_loadParamsLastDir = RecentDirs::get("gui-load-params");
			s_loadParamsSeeded = true;
		}
		if (ImGui::Button("Load Parameters")) {
			NFD::OpenDialog(inputIniFile, &iniFileFilter, 1,
				s_loadParamsLastDir.empty() ? nullptr : s_loadParamsLastDir.c_str());
		}
		if (inputIniFile) {
			s_loadParamsLastDir = std::filesystem::path(inputIniFile.get()).parent_path().string();
			RecentDirs::set("gui-load-params", s_loadParamsLastDir);
			pm.parseIni(inputIniFile.get());
			saveRecent(); // 18B
			inputIniFile.reset();
		}

		static NFD::UniquePathU8 outputIniFile;
		static std::string s_saveParamsLastDir;
		static bool s_saveParamsSeeded = false;
		if (!s_saveParamsSeeded) {
			s_saveParamsLastDir = RecentDirs::get("gui-save-params");
			s_saveParamsSeeded = true;
		}
		ImGui::SameLine();
		if (ImGui::Button("Save Parameters")) {
			NFD::SaveDialog(outputIniFile, &iniFileFilter, 1,
				s_saveParamsLastDir.empty() ? nullptr : s_saveParamsLastDir.c_str());
		}
		if (outputIniFile) {
			s_saveParamsLastDir = std::filesystem::path(outputIniFile.get()).parent_path().string();
			RecentDirs::set("gui-save-params", s_saveParamsLastDir);
			std::ofstream ofs{ outputIniFile.get()};
			if (ofs) {
				pm.writeOptions(ofs, ParamCategory::data);
				ofs << "\n";
				pm.writeOptions(ofs, ParamCategory::computer);
				ofs << "\n";
				pm.writeOptions(ofs, ParamCategory::process);
			}
			else {
				LazuliLogger::getLogger().logWarning("Unable to write options to " + std::string(outputIniFile.get()));
			}
			saveRecent(); // 18B
			outputIniFile.reset();
		}

		ImGui::SameLine();
		if (ImGui::Button("Save Parameters as Default")) {
			std::filesystem::path defaultini = executableFilePath();
			defaultini = defaultini.parent_path() / "lazulidefault.ini";
			std::ofstream ofs{ defaultini.string() };
			if (ofs) {
				pm.writeOptions(ofs, ParamCategory::computer);
				ofs << "\n";
				pm.writeOptions(ofs, ParamCategory::process);
			}
			else {
				LazuliLogger::getLogger().logWarning("Unable to write options to " + defaultini.string());
			}
			LazuliLogger::getLogger().logMessage("Current parameters written to " + defaultini.string());
		}

		// 18D — Reset button
		ImGui::SameLine();
		if (ImGui::Button("Reset")) {
			pm.reset();
			std::filesystem::path defaultini =
				std::filesystem::path(executableFilePath()).parent_path() / "lazulidefault.ini";
			if (std::filesystem::exists(defaultini)) {
				pm.parseIni(defaultini.string());
			}
		}

		//ImGui::SameLine();
		//if (ImGui::Button("Check Data for Issues")) {
		//	_displayDataIssuesWindow = true;
		//};
		ImGui::EndDisabled();
		_renderLogger();
		//_dataIssuesWindow();
	}

	template<class RUNNERTYPE>
	inline void LazuliGui<RUNNERTYPE>::_generalOptionsTab()
	{
		ParameterManager& pm = parameterManager();

		// CRS / units mismatch warning — rendered BEFORE the child panels so it
		// is always visible at the top of the tab.
		// Uses userCrsSpecification() (cached, zero-cost) not outputCrs()
		// which would trigger prepareForRun() and freeze the UI.
		if (!pm.outUnits().isUnknown()) {
			const CoordRef& userCrs = pm.userCrsSpecification();
			if (userCrs.isEmpty()) {
				bool wantFeet = !pm.outUnits().isConsistent(linearUnitPresets::meter);
				if (wantFeet) {
					// Cat 22 (Same-as-LAS path) — the LAS-native CRS is auto-altered at
					// run time via CoordRef::withAlteredLinearUnits inside
					// LasFileParameter::prepareForRun, so foot output works even when
					// the LAS files are in a metric CRS. Show as informational.
					ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.6f, 0.8f, 1.0f, 1.0f));
					ImGui::TextWrapped(
						"[i] Output CRS is 'Same as LAS Files'. If those files use a metric CRS, "
						"the CRS will be re-expressed in %s at run time so output values are "
						"in the selected horizontal unit.",
						pm.outUnits().name().c_str());
					ImGui::PopStyleColor();
					ImGui::Spacing();
				}
			} else if (userCrs.isProjected()) {
				auto xyUnits = userCrs.getXYLinearUnits();
				if (xyUnits.has_value() && !pm.outUnits().isConsistent(*xyUnits)) {
					// Cat 22 — mismatch is auto-resolved at run time via
					// CoordRef::withAlteredLinearUnits. Show as informational.
					ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.6f, 0.8f, 1.0f, 1.0f));
					ImGui::TextWrapped(
						"[i] Output CRS is natively in %s; it will be re-expressed in %s "
						"to match the selected horizontal output unit.",
						xyUnits->name().c_str(),
						pm.outUnits().name().c_str());
					ImGui::PopStyleColor();
					ImGui::Spacing();
				}
			}
		}

		ImGui::BeginChild("##optionstab", ImGui::GetContentRegionAvail(), false);
		static constexpr int columns = 2;
		static constexpr int rows = 2;
		static ImVec2 subAreaSize = { ImGui::GetContentRegionMax().x / columns - 5, ImGui::GetContentRegionMax().y / rows - 5 };

		ImGui::BeginChild("units", subAreaSize, true, 0);
		ImGui::PushID("horiz");
		pm.renderGui<OutUnitParameter>();
		ImGui::PopID();
		ImGui::Spacing();
		ImGui::Separator();
		ImGui::Spacing();
		ImGui::PushID("vert");
		pm.renderGui<VertUnitsParameter>();
		ImGui::PopID();
		ImGui::EndChild();

		ImGui::SameLine();
		ImGui::BeginChild("alignment", subAreaSize, true, 0);
		pm.renderGui<AlignmentParameter>();
		ImGui::EndChild();

		ImGui::BeginChild("filter", subAreaSize, true, 0);
		pm.renderGui<FilterParameter>();
		ImGui::EndChild();

		ImGui::SameLine();
		ImGui::BeginChild("computer", subAreaSize, true, 0);
		pm.renderGui<ComputerParameter>();
		ImGui::EndChild();

		ImGui::EndChild();
	}

	template<class RUNNERTYPE>
	inline void LazuliGui<RUNNERTYPE>::_productsTab()
	{
		//check boxes for what to compute at the top
		//then tabs for each of those to customize them
		ParameterManager& pm = parameterManager();
		const bool running = _runner->isRunning();

		ImGui::BeginChild("products", ImVec2(ImGui::GetContentRegionAvail().x, 235), true, 0);
		ImGui::BeginDisabled(running);
		pm.renderGui<WhichProductsParameter>();
		ImGui::EndDisabled();
		ImGui::EndChild();

		// Sub-tab bar headers stay interactive during a run so the user can
		// flip between Point Metrics / CSM / Tree ID / Topo / Fine-Scale
		// Intensity / QA Report / Flightlines to inspect settings. Only the
		// parameter content inside each sub-tab is greyed.
		ImGui::BeginTabBar("producttabs");

		if (pm.doPointMetrics() && ImGui::BeginTabItem("Point Metrics")) {
			ImGui::BeginDisabled(running);
			pm.renderGui<PointMetricParameter>();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}
		if (pm.doCsm() && ImGui::BeginTabItem("Canopy Surface Model")) {
			ImGui::BeginDisabled(running);
			pm.renderGui<CsmParameter>();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}
		if (pm.doTaos() && ImGui::BeginTabItem("Tree ID")) {
			ImGui::BeginDisabled(running);
			pm.renderGui<TaoParameter>();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}
		if (pm.doTopo() && ImGui::BeginTabItem("Topography")) {
			ImGui::BeginDisabled(running);
			pm.renderGui<TopoParameter>();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}
		if (pm.doFineInt() && ImGui::BeginTabItem("Fine-Scale Intensity")) {
			ImGui::BeginDisabled(running);
			pm.renderGui<FineIntParameter>();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}
		// Cat 33: QA Report tab is always visible; QaParameter's renderGui handles its own enable/disable.
		if (ImGui::BeginTabItem("QA Report")) {
			ImGui::BeginDisabled(running);
			pm.renderGui<QaParameter>();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}
		// Cat 34: Flightlines tab is always visible; FlightlineParameter's renderGui handles its own enable/disable.
		if (ImGui::BeginTabItem("Flightlines")) {
			ImGui::BeginDisabled(running);
			pm.renderGui<FlightlineParameter>();
			ImGui::EndDisabled();
			ImGui::EndTabItem();
		}

		ImGui::EndTabBar();
	}

	template<class RUNNERTYPE>
	inline void LazuliGui<RUNNERTYPE>::_aoiTab()
	{
		ParameterManager& pm = parameterManager();

		pm.renderGui<AoIParameter>();
	}

	template<class RUNNERTYPE>
	inline void LazuliGui<RUNNERTYPE>::_renderLogger()
	{
		ImGuiWindowFlags flags = ImGuiWindowFlags_HorizontalScrollbar;
		ImGui::BeginChild("log", ImGui::GetContentRegionAvail(), true, flags);
		auto& log = LazuliLogger::getLogger();
		log.renderGui();
		ImGui::EndChild();
	}

	template<class RUNNERTYPE>
	inline void LazuliGui<RUNNERTYPE>::_dataIssuesWindow()
	{

		if (!_displayDataIssuesWindow) {
			return;
		}
		ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize;
		ImGui::SetNextWindowSize(ImVec2(600, 400));
		ImGui::SetNextWindowPos(ImVec2(10, 50));
		if (!ImGui::Begin("##dataissueswindow", &_displayDataIssuesWindow, flags)) {
			ImGui::End();
			return;
		}

		//This code is in desperate need of a refactor, but I'm not ready to do that yet. I don't want to delete the implementation, so instead I'm just commenting it out for now.
		/*static std::unique_ptr<LazuliData::DataIssues> dataIssues;

		static bool threadWorking = false;
		auto threadFunc = [&]() {
			dataIssues = std::make_unique<LazuliData::DataIssues>(LazuliData::getDataObject().checkForDataIssues());
			threadWorking = false;
		};

		std::thread calcIssuesThread;
		if (!threadWorking && !dataIssues) {
			threadWorking = true;
			calcIssuesThread = std::thread(threadFunc);
			calcIssuesThread.detach();
		}
		if (threadWorking) {
			ImGui::Text("Working...");
			ImGui::Text("This may take a few minutes.");
			ImGui::End();
			return;
		}
		int issueCount = 0;
		LazuliData::DataIssues& di = *dataIssues;
		ImGuiWindowFlags childflags = ImGuiWindowFlags_HorizontalScrollbar;
		ImGui::BeginChild("##dataissueschild", { ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y * 0.9f }, false, childflags);
		if (di.failedLas.size() > 0) {
			static bool showFailedLas = false;
			issueCount++;
			ImGui::Text((std::to_string(di.failedLas.size()) + " las/laz files failed to read.").c_str());
			ImGui::SameLine();
			if (!showFailedLas) {
				if (ImGui::Button("Show##failedlas")) {
					showFailedLas = true;
				}
			}
			else {
				if (ImGui::Button("Hide##failedlas")) {
					showFailedLas = false;
				}
				for (size_t i = 0; i < di.failedLas.size(); ++i) {
					ImGui::Text("\t");
					ImGui::SameLine();
					ImGui::Text(di.failedLas[i].c_str());
				}
			}
			ImGui::Text("\n\n");
		}

		if (di.successfulLas.size() == 0) {
			ImGui::Text("No las/laz files found\n\n");
			issueCount++;
		}

		if (di.successfulDem.size() == 0) {
			ImGui::Text("No dem files successfully read\n\n");
			issueCount++;
		}

		if (di.byFileYear.size() > 1) {
			ImGui::Text("Not all las files were created in the same year.\nProcessing multiple acquisitions in one run may cause problems.\nProceed cautiously.\n\n");
			issueCount++;
		}

		if (di.byCrs.size() > 1) {
			ImGui::Text("The las files contain multiple\nCoordinate Reference Systems.\nProcessing multiple acquisitions in one run may cause problems.\nProceed cautiously.\n\n");
			issueCount++;
		}

		int percentInDem = (int)((double)di.cellsInDem / (double)di.cellsInLas * 100.);
		if (di.cellsInDem > 0 && percentInDem < 100) {
			issueCount++;
			std::string message = "Only " + std::to_string(percentInDem) + "% of las bounding boxes covered by dems.\n"
				"If this value is close to 100%, it may be an artifact and not an issue.\n\n";
			ImGui::TextUnformatted(message.c_str());
		}

		if (di.byCrs.contains(CoordRef())) {
			ImGui::Text("Some las files don't have their CRS specified in their header.\n\n");
			issueCount++;
		}

		for (auto& v : di.byCrs) {
			if (v.first.getZUnits().status == unitStatus::inferredFromCRS) {
				std::string msg = v.first.getShortName() + " in las file does not specify Z units.\nGuessing " + v.first.getZUnits().name + "\n\n";
				ImGui::Text(msg.c_str());
				issueCount++;
			}
		}

		for (auto& v : di.demByCrs) {
			if (v.first.getZUnits().status == unitStatus::inferredFromCRS) {
				std::string msg = v.first.getShortName() + " in DEM does not specify Z units.\nGuessing " + v.first.getZUnits().name + "\n\n";
				ImGui::Text(msg.c_str());
				issueCount++;
			}
		}

		if (di.totalArea > 0 && di.overlapArea > 0.01 * di.totalArea) {
			int percent = (int)(di.overlapArea / di.totalArea * 100.);
			std::string msg = std::to_string(percent) + "% of area is covered by the extent of multiple las files.\n"
				"If points are duplicated, that can produce bad metrics.\n"
				"If this value is close to 0%, it may be an artifact and not an issue.\n\n";
			ImGui::TextUnformatted(msg.c_str());
			issueCount++;
		}

		if (di.pointsInSample) {
			int percentAfterFilters = (int)((double)di.pointsAfterFilters / (double)di.pointsInSample * 100.);
			int percentAfterDem = (int)((double)di.pointsAfterDem / (double)di.pointsInSample * 100.);

			if (percentAfterDem < 100) {
				ImGui::Text("In a sample las file,\n");
				std::string demMsg = std::to_string(percentAfterDem) + "% of points passed filters";
				ImGui::TextUnformatted(demMsg.c_str());
				ImGui::Text("If this number is unexpectedly low, it may be an issue with your DEMs");
				std::string filterMsg = "(" + std::to_string(percentAfterFilters) + "% of points passed filters ignoring the DEM)";
				ImGui::TextUnformatted(filterMsg.c_str());
			}
		}

		if (issueCount == 0) {
			ImGui::Text("No issues detected.");
		}
		ImGui::EndChild();
		*/
		if (ImGui::Button("Okay")) {
			_displayDataIssuesWindow = false;
			//dataIssues.reset();
		}
		ImGui::End();
	}

	template<class RUNNERTYPE>
	inline void LazuliGui<RUNNERTYPE>::_mapTab()
	{
		// 17F — Layer toggles
		static bool s_showTiles = true;
		static bool s_showLas   = true;
		static bool s_showDtm   = true;
		ImGui::Checkbox("Processing Tiles", &s_showTiles); ImGui::SameLine();
		ImGui::Checkbox("LiDAR Files",      &s_showLas);   ImGui::SameLine();
		ImGui::Checkbox("DTM Files",        &s_showDtm);   ImGui::SameLine();

		// Fit-to-data button
		static float s_scale   = 0.f; // 0 = needs auto-fit
		static float s_offsetX = 0.f;
		static float s_offsetY = 0.f;
		if (ImGui::Button("Fit to Data")) { s_scale = 0.f; }

		// Generate Map Preview — kicks off a runner that runs only prepareForRun()
		// (populates layout, lasExtents, demExtents) and then exits. Reuses the
		// same thread plumbing as Start Run; the existing _runner->isRunning()
		// guard prevents double-launch. Map cache snapshots the populated data
		// once the layout pointer changes.
		ImGui::SameLine();
		{
			ParameterManager& pmMap = parameterManager();
			ImGui::BeginDisabled(_runner->isRunning());
			if (ImGui::Button("Generate Map Preview")) {
				pmMap.setCheckUnitsMode(false);
				pmMap.setMapPreviewMode(true);
				_runner.reset(new RUNNERTYPE());
				LazuliLogger::getLogger().reset();
				auto f = [&] { _runner->processFullArea(); };
				_runThread = std::thread(f);
				_runThread.detach();
			}
			ImGui::EndDisabled();
		}

		// 17B — Canvas setup
		// Reserve vertical space at the bottom for the progress legend (BUG-17-01).
		// Without this, the canvas consumes the full GetContentRegionAvail().y and the
		// legend rendered afterward is pushed below the tab's visible region.
		const float legendReservedY = ImGui::GetFrameHeightWithSpacing();
		ImVec2 canvasSize   = ImGui::GetContentRegionAvail();
		canvasSize.y        = std::max(10.f, canvasSize.y - legendReservedY);
		if (canvasSize.x < 10.f || canvasSize.y < 10.f) return;
		ImVec2 canvasOrigin = ImGui::GetCursorScreenPos();
		ImVec2 canvasEnd    = { canvasOrigin.x + canvasSize.x, canvasOrigin.y + canvasSize.y };

		// Register canvas as an invisible button so ImGui handles hover/active
		ImGui::InvisibleButton("##mapcanvas", canvasSize);
		bool canvasHovered = ImGui::IsItemHovered();
		bool canvasActive  = ImGui::IsItemActive();

		ImDrawList* draw = ImGui::GetWindowDrawList();
		draw->AddRectFilled(canvasOrigin, canvasEnd, IM_COL32(30, 30, 30, 255));
		draw->PushClipRect(canvasOrigin, canvasEnd, true);

		// Gather data — extents are cached to avoid triggering disk I/O every frame.
		// lasExtents()/demExtents() call prepareForRun() internally which scans files;
		// we only refresh the cache when a run completes (layout pointer changes).
		ParameterManager& pm   = parameterManager();
		auto layout            = pm.layout();
		const auto& statuses   = LazuliLogger::getLogger().tileStatuses();

		static const Raster<bool>* s_prevLayout = nullptr;
		static std::vector<Extent> s_lasExts;
		static std::vector<Extent> s_demExts;
		static double s_wXMin = 0, s_wXMax = 1, s_wYMin = 0, s_wYMax = 1;
		static bool   s_boundsSet = false;

		if (layout.get() != s_prevLayout) {
			// Layout changed → a new run has prepared data; safe to snapshot extents
			s_prevLayout = layout.get();
			s_scale      = 0.f;  // trigger auto-fit
			s_boundsSet  = false; // force full bounds recompute
			if (layout) {
				s_lasExts = pm.lasExtents();
				s_demExts = pm.demExtents();
			}
			else {
				s_lasExts.clear();
				s_demExts.clear();
			}
		}

		const auto& lasExts = s_lasExts;
		const auto& demExts = s_demExts;

		// Full bounds: ALL available data — defines the stable world coordinate system.
		// This must never change based on layer toggles or the w2s transform jumps.
		// Recompute full bounds whenever layout changes (same trigger as cache refresh)
		{
			bool anyData = false;
			double bx0=0,bx1=1,by0=0,by1=1;
			auto expand = [&](double x0,double x1,double y0,double y1){
				if (!anyData){bx0=x0;bx1=x1;by0=y0;by1=y1;anyData=true;}
				else{bx0=std::min(bx0,x0);bx1=std::max(bx1,x1);by0=std::min(by0,y0);by1=std::max(by1,y1);}
			};
			for (const auto& e : lasExts) expand(e.xmin(),e.xmax(),e.ymin(),e.ymax());
			for (const auto& e : demExts) expand(e.xmin(),e.xmax(),e.ymin(),e.ymax());
			if (layout) expand(layout->xmin(),layout->xmax(),layout->ymin(),layout->ymax());
			if (anyData) { s_wXMin=bx0; s_wXMax=bx1; s_wYMin=by0; s_wYMax=by1; s_boundsSet=true; }
		}

		// Auto-fit / Fit to Data: fit view to checked layers only
		if (s_boundsSet && s_scale == 0.f) {
			double fx0=0,fx1=1,fy0=0,fy1=1; bool fAny=false;
			auto fExpand = [&](double x0,double x1,double y0,double y1){
				if (!fAny){fx0=x0;fx1=x1;fy0=y0;fy1=y1;fAny=true;}
				else{fx0=std::min(fx0,x0);fx1=std::max(fx1,x1);fy0=std::min(fy0,y0);fy1=std::max(fy1,y1);}
			};
			if (s_showLas)   for (const auto& e : lasExts) fExpand(e.xmin(),e.xmax(),e.ymin(),e.ymax());
			if (s_showDtm)   for (const auto& e : demExts) fExpand(e.xmin(),e.xmax(),e.ymin(),e.ymax());
			if (s_showTiles && layout) fExpand(layout->xmin(),layout->xmax(),layout->ymin(),layout->ymax());
			if (!fAny) { fx0=s_wXMin; fx1=s_wXMax; fy0=s_wYMin; fy1=s_wYMax; fAny=true; }
			double ww = fx1-fx0, wh = fy1-fy0;
			if (fAny && ww > 0 && wh > 0) {
				float sx = (float)(canvasSize.x * 0.9 / ww);
				float sy = (float)(canvasSize.y * 0.9 / wh);
				s_scale   = std::min(sx, sy);
				// offset so the fit extent is centered, expressed in the full world coordinate system
				s_offsetX = (float)(canvasSize.x * 0.5 - (fx0 + ww*0.5 - s_wXMin) * s_scale);
				s_offsetY = (float)(canvasSize.y * 0.5 - (s_wYMax - (fy0 + wh*0.5)) * s_scale);
			}
		}

		double wXMin = s_wXMin, wYMax = s_wYMax;

		// World → screen transform (local lambda)
		auto w2s = [&](double wx, double wy) -> ImVec2 {
			return {
				canvasOrigin.x + s_offsetX + (float)((wx - wXMin) * s_scale),
				canvasOrigin.y + s_offsetY + (float)((wYMax - wy) * s_scale)
			};
		};

		if (s_boundsSet && s_scale > 0.f) {

			// 17E — Processing tile layer (viewport-culled for performance)
			// Renders whenever layout is set; status defaults to Unknown (dark) before initTileMap()
			if (s_showTiles && layout) {
				double xres = layout->xres(), yres = layout->yres();
				// Visible world range
				double visXMin = wXMin + (-s_offsetX)              / s_scale;
				double visXMax = wXMin + (canvasSize.x - s_offsetX)/ s_scale;
				double visYMax = wYMax - (-s_offsetY)              / s_scale;
				double visYMin = wYMax - (canvasSize.y - s_offsetY)/ s_scale;

				rowcol_t cMin = (rowcol_t)std::max(0.0, std::floor((visXMin - layout->xmin()) / xres));
				rowcol_t cMax = (rowcol_t)std::min((double)layout->ncol()-1, std::ceil((visXMax - layout->xmin()) / xres));
				rowcol_t rMin = (rowcol_t)std::max(0.0, std::floor((layout->ymax() - visYMax) / yres));
				rowcol_t rMax = (rowcol_t)std::min((double)layout->nrow()-1, std::ceil((layout->ymax() - visYMin) / yres));

				for (rowcol_t r = rMin; r <= rMax; ++r) {
					for (rowcol_t c = cMin; c <= cMax; ++c) {
						cell_t cell = (cell_t)r * layout->ncol() + c;
						if (!layout->atCellUnsafe(cell).has_value()) continue;

						TileStatus st = (cell < (cell_t)statuses.size()) ? statuses[(size_t)cell] : TileStatus::Unknown;
						ImU32 col;
						switch (st) {
						case TileStatus::Pending:    col = IM_COL32(120,120,120,200); break;
						case TileStatus::Processing: col = IM_COL32(255,200,  0,200); break;
						case TileStatus::Complete:   col = IM_COL32(  0,200, 80,200); break;
						case TileStatus::NoData:     col = IM_COL32( 60, 80,120,200); break;
						case TileStatus::Failed:     col = IM_COL32(220, 40, 40,200); break;
						default:                     col = IM_COL32( 50, 50, 50,200); break;
						}
						double xL = layout->xmin() + c * xres;
						double yT = layout->ymax() - r * yres;
						ImVec2 tl = w2s(xL,       yT);
						ImVec2 br = w2s(xL + xres, yT - yres);
						draw->AddRectFilled(tl, br, col);
						draw->AddRect(tl, br, IM_COL32(0,0,0,60));
					}
				}
			}

			// 17C — LAS file extents
			if (s_showLas) {
				// Outlines are colored by how far along each file is. Files refused when their
				// headers were read come after the files of lasExts and are drawn as well.
				// Before a run has started there are no records, and every outline is blue.
				// The records are copied twice a second rather than every frame: a large
				// project has many thousands of them.
				static std::vector<InputFileRecord> fileRecords;
				static double lastRecordTime = -1.;
				if (lastRecordTime < 0. || ImGui::GetTime() - lastRecordTime > 0.5) {
					fileRecords = LazuliLogger::getLogger().inputFiles();
					lastRecordTime = ImGui::GetTime();
				}
				auto drawOutline = [&](double xmin, double xmax, double ymin, double ymax, InputFileStatus status) {
					ImU32 color = IM_COL32(80,140,255,220);
					float thickness = 1.5f;
					switch (status) {
					case InputFileStatus::Reading:    color = IM_COL32(255,200,  0,255); thickness = 2.5f; break;
					case InputFileStatus::Done:       color = IM_COL32(  0,230,110,220); break;
					case InputFileStatus::NoPoints:
					case InputFileStatus::Skipped:    color = IM_COL32(150,150,150,220); break;
					case InputFileStatus::Damaged:
					case InputFileStatus::Unreadable:
					case InputFileStatus::Failed:     color = IM_COL32(255, 50, 50,255); thickness = 2.5f; break;
					default: break;
					}
					draw->AddRect(w2s(xmin, ymax), w2s(xmax, ymin), color, 0.f, 0, thickness);
				};
				for (size_t i = 0; i < lasExts.size(); ++i) {
					InputFileStatus status = i < fileRecords.size() ? fileRecords[i].status : InputFileStatus::Pending;
					drawOutline(lasExts[i].xmin(), lasExts[i].xmax(), lasExts[i].ymin(), lasExts[i].ymax(), status);
				}
				for (size_t i = lasExts.size(); i < fileRecords.size(); ++i) {
					const InputFileRecord& record = fileRecords[i];
					if (record.hasExtent) {
						drawOutline(record.xmin, record.xmax, record.ymin, record.ymax, record.status);
					}
				}
			}

			// 17D — DTM file extents
			if (s_showDtm) {
				for (const auto& e : demExts) {
					ImVec2 tl = w2s(e.xmin(), e.ymax());
					ImVec2 br = w2s(e.xmax(), e.ymin());
					draw->AddRect(tl, br, IM_COL32(255,160,60,220), 0.f, 0, 1.5f);
				}
			}

			// 17G — Hover tooltip
			if (s_showTiles && layout && canvasHovered) {
				ImVec2 mouse = ImGui::GetMousePos();
				float mLocalX = mouse.x - canvasOrigin.x;
				float mLocalY = mouse.y - canvasOrigin.y;
				double wx = wXMin + (mLocalX - s_offsetX) / s_scale;
				double wy = wYMax - (mLocalY - s_offsetY) / s_scale;
				rowcol_t c = (rowcol_t)std::floor((wx - layout->xmin()) / layout->xres());
				rowcol_t r = (rowcol_t)std::floor((layout->ymax() - wy) / layout->yres());
				if (c >= 0 && c < layout->ncol() && r >= 0 && r < layout->nrow()) {
					cell_t cell = (cell_t)r * layout->ncol() + c;
					if (layout->atCellUnsafe(cell).has_value()) {
						TileStatus st = (cell < (cell_t)statuses.size()) ? statuses[(size_t)cell] : TileStatus::Unknown;
						const char* stStr = "Unknown";
						switch (st) {
						case TileStatus::Pending:    stStr = "Pending";    break;
						case TileStatus::Processing: stStr = "Processing"; break;
						case TileStatus::Complete:   stStr = "Complete";   break;
						case TileStatus::NoData:     stStr = "No Data";    break;
						case TileStatus::Failed:     stStr = "Failed";     break;
						default: break;
						}
						ImGui::BeginTooltip();
						ImGui::Text("%s", pm.layoutTileName(cell).c_str());
						ImGui::Text("Row %d  Col %d", r + 1, c + 1);
						ImGui::Text("Status: %s", stStr);
						ImGui::EndTooltip();
					}
				}
			}
		}

		draw->PopClipRect();

		// 17B — Pan (drag) and zoom (scroll)
		if (canvasActive && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
			s_offsetX += ImGui::GetIO().MouseDelta.x;
			s_offsetY += ImGui::GetIO().MouseDelta.y;
		}
		if (canvasHovered) {
			float wheel = ImGui::GetIO().MouseWheel;
			if (wheel != 0.f && s_scale > 0.f) {
				ImVec2 mouse    = ImGui::GetMousePos();
				float mLocalX   = mouse.x - canvasOrigin.x;
				float mLocalY   = mouse.y - canvasOrigin.y;
				float factor    = (wheel > 0.f) ? 1.1f : (1.f / 1.1f);
				s_offsetX       = mLocalX + (s_offsetX - mLocalX) * factor;
				s_offsetY       = mLocalY + (s_offsetY - mLocalY) * factor;
				s_scale        *= factor;
			}
		}

		// Legend (rendered in the strip reserved above via legendReservedY; BUG-17-01)
		if (!s_showTiles && !s_showLas) return;
		auto legendEntry = [&](ImU32 color, const char* label) {
			ImDrawList* ld = ImGui::GetWindowDrawList();
			ImVec2 pos = ImGui::GetCursorScreenPos();
			ld->AddRectFilled(pos, { pos.x+12.f, pos.y+12.f }, color);
			ImGui::Dummy({ 14.f, 12.f }); ImGui::SameLine();
			ImGui::Text(label); ImGui::SameLine(0.f, 16.f);
		};
		if (s_showTiles) {
			legendEntry(IM_COL32(120,120,120,200), "Pending");
			legendEntry(IM_COL32(255,200,  0,200), "Processing");
			legendEntry(IM_COL32(  0,200, 80,200), "Complete");
			legendEntry(IM_COL32( 60, 80,120,200), "No Data");
			legendEntry(IM_COL32(220, 40, 40,200), "Failed");
		}
		if (s_showLas) {
			auto outlineEntry = [&](ImU32 color, const char* label) {
				ImVec2 pos = ImGui::GetCursorScreenPos();
				ImGui::GetWindowDrawList()->AddRect(pos, { pos.x+12.f, pos.y+12.f }, color, 0.f, 0, 2.f);
				ImGui::Dummy({ 14.f, 12.f }); ImGui::SameLine();
				ImGui::Text(label); ImGui::SameLine(0.f, 16.f);
			};
			outlineEntry(IM_COL32( 80,140,255,220), "File");
			outlineEntry(IM_COL32(255,200,  0,255), "Reading");
			outlineEntry(IM_COL32(  0,230,110,220), "Read");
			outlineEntry(IM_COL32(150,150,150,220), "No points used");
			outlineEntry(IM_COL32(255, 50, 50,255), "Damaged or failed");
		}
		ImGui::NewLine();
	}

	template<class RUNNERTYPE>
	inline void LazuliGui<RUNNERTYPE>::_modsTab()
	{
		ImGui::BeginChild("##mods", ImGui::GetContentRegionAvail());
		ImGui::BeginTabBar("##modtabs");
		for (size_t i = 0; i < _mods.size(); ++i) {
			_mods[i].renderer(_mods[i].name);
		}
		ImGui::EndTabBar();
		ImGui::EndChild();
	}

	//forcing the compiler to check that this template is fine without having to go to other static libraries.
	class EmptyRunner {
	public:
		void processFullArea() {}
		bool isRunning() { return false; }
		void sendAbortSignal() {}
	};
	template class LazuliGui<EmptyRunner>;
}

#endif