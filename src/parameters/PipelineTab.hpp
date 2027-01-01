#pragma once
#ifndef LP_PIPELINETAB_H
#define LP_PIPELINETAB_H

#include"param_pch.hpp"
#include"..\utils\PipelineSession.hpp"

namespace lazuli {

	//The FUSION2 Pipeline tab: sets up, starts, watches, stops, and resumes FUSION2 pipelines.
	//It uses nothing of Lazuli's own run, so either can be going while the other is used.
	class PipelineTab {
	public:
		//programFolder holds the tab's settings file, and is the first place looked in for the FUSION2 tools.
		explicit PipelineTab(const std::filesystem::path& programFolder = thisProgramFolder());

		//Call between BeginTabBar and EndTabBar.
		void renderTabItem();

	private:
		void _startUp();

		//left side
		void _renderSettings();
		void _renderTools();
		void _renderData();
		void _renderTiles();
		void _renderStages();
		void _renderOptions(const std::vector<PipelineOptionSpec>& options);
		void _renderSettingsFile();
		void _folderInput(const char* label, std::string& value, const char* recentName, const char* help);

		//right side
		void _renderButtons();
		void _renderConfirmations();
		void _renderStatus();
		void _renderMap(float height);
		void _renderDetails();
		void _renderFailedTiles(const RunSnapshot& run);
		void _renderInputFiles(const RunSnapshot& run);
		void _renderCommand();
		void _renderLog();

		//asks first when the run may still be going on another computer
		void _launchOrAsk(PipelineAction action);
		void _launch(PipelineAction action, bool confirmedOtherComputer);
		std::filesystem::path _tileLog(const RunSnapshot& run, size_t tile) const;

		std::filesystem::path _settingsFile;
		PipelineSession _session;
		bool _started = false;
		bool _selectTab = false;
		std::string _settingsFileProblem;

		//View of the map. Scale is in pixels per map unit. Until the user moves the map, all tiles are kept in view.
		bool _keepFitted = true;
		double _scale = 1;
		double _centerX = 0, _centerY = 0;
		std::shared_ptr<const std::vector<RunTileLayout>> _mapTiles;
		double _minX = 0, _minY = 0, _maxX = 0, _maxY = 0;
		bool _hasExtent = false;
		int _selectedTile = -1;

		PipelineAction _pendingAction = PipelineAction::run;
		BackgroundValue<std::string> _logReader;
		std::string _logText;
		std::filesystem::path _logShown;
		double _logTime = -1000;
	};
}

#endif
