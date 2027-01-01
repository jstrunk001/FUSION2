#pragma once
#ifndef LP_LAZULILOGGER_H
#define LP_LAZULILOGGER_H

#include<string>
#include<unordered_map>
#include<vector>
#include<mutex>
#include<chrono>
#include<iostream>
#include<fstream>
#include<filesystem>

namespace lazuli {

	enum class TileStatus {
		Unknown,    // empty grid cell (no valid tile)
		Pending,    // valid tile, not yet started
		Processing, // currently being processed
		Complete,   // finished successfully
		NoData,     // valid tile but contained no point data
		Failed      // threw an exception
	};

	class LazuliLogger {
	public:
		static LazuliLogger& getLogger();

		void renderGui();

		void setProgress(const std::string& displayString, int total = 0, bool needEllipsis = true);
		void incrementTask(const std::string& message = "");

		void logMessage(const std::string& s);
		void logVerbose(const std::string& s);

		void logWarning(const std::string& s);
		void logError(const std::string& s);

		// Persistent alert banner — shown in red above the log until cleared.
		// Call setAlertBanner() to post a warning that must not be missed.
		void setAlertBanner(const std::string& msg);
		void clearAlertBanner();

		void setVerbose(bool enabled);

		void reset();

		void beginVerboseBenchmarkTimer(const std::string& what);
		void pauseVerboseBenchmarkTimer(const std::string& what);
		void endVerboseBenchmarkTimer(const std::string& what);

		void turnOnVerboseBenchmarking();
		void turnOffVerboseBenchmarking();

		void setNThread(int nThread);

		void setLogFile(const std::filesystem::path& fileName);
		void closeLogFile();

		void initTileMap(int nrow, int ncol);
		void setTileStatus(size_t tile, TileStatus status);

		// Read-only accessors for GUI rendering — no mutex, benign race for display
		const std::vector<TileStatus>& tileStatuses() const { return _tileStatuses; }
		int tileMapNRow() const { return _tileNRow; }
		int tileMapNCol() const { return _tileNCol; }

	private:
		LazuliLogger();

		LazuliLogger(const LazuliLogger& other) = delete;
		LazuliLogger& operator=(const LazuliLogger& other) = delete;
		LazuliLogger(LazuliLogger&& other) = default;
		LazuliLogger& operator=(LazuliLogger&& other) = default;

		void _updateEllipsis();

		void _renderMessages();
		void _renderTileMap();

		std::vector<std::string> _progressTracker;
		std::vector<std::string> _incrementStrings;

		int _totalForTask = 0;
		int _currentOutOfTotal = 0;

		int _frameCounter = 0;

		bool _verboseEnabled = false;

		bool _needTimer = false;
		std::string _lastProgressNoEllipsis;

		mutable std::unique_ptr<std::mutex> _mut;

		void _updateIncStr();

		bool _displayVerboseBenchmark = false;

		int _nThread = 1;

		struct Message {

			enum class Type {
				Message, Warning, Error
			};

			std::string msg;
			Type type;

			Message(const std::string& msg, Type type) : msg(msg), type(type) {}
			void render();
		};
		std::list<Message> _messages;

		using Time = std::chrono::steady_clock::time_point;
		using Duration = std::chrono::duration<long long, std::nano>;
		struct BenchmarkTimer {
			Duration beforeLastPause;
			Time lastStarted;
			bool currentlyRunning;
			BenchmarkTimer() : beforeLastPause(0), lastStarted(std::chrono::high_resolution_clock::now()), currentlyRunning(true) {}
			BenchmarkTimer(Time startTime) : beforeLastPause(0), lastStarted(startTime), currentlyRunning(true) {}
		};
		class BenchmarkInfo {
		public:
			BenchmarkInfo();
			void stopTimer();
			Duration timeSinceStart();
			std::optional<Duration> meanDuration();

			void beginOnThisThread();
			void endOnThisThread();
			void pauseOnThisThread();

		private:
			std::vector<Duration> finishedTimers;
			std::unordered_map<std::thread::id, BenchmarkTimer> activeTimers;
			Time startTime;
			Time endTime;
			bool isRunning;
		};

		std::vector<std::optional<BenchmarkInfo>> _mainProgressTimers;
		std::unordered_map<std::string, BenchmarkInfo> _verboseTimers;

		void _renderVerboseBenchmarkWindow();

		std::ofstream _logFile;

		void _writeToLogFile(const std::string& s);

		std::string _alertBanner; // empty = no banner

		std::vector<TileStatus> _tileStatuses;
		int _tileNRow = 0;
		int _tileNCol = 0;
	};
}

#endif