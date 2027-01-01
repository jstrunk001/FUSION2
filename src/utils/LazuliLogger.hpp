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

	// How far along an input point cloud (or input raster) is
	enum class InputFileStatus {
		Pending,    // not yet started
		Reading,    // being read now
		Done,       // read to the end
		NoPoints,   // read to the end, but no point passed the filters
		Skipped,    // outside the area of interest
		Damaged,    // opened, but fewer points could be read than the header says
		Unreadable, // could not be opened
		Failed      // read, but an error stopped its processing
	};

	struct InputFileRecord {
		std::string path;
		InputFileStatus status = InputFileStatus::Pending;
		uint64_t pointsExpected = 0;
		uint64_t pointsRead = 0;
		bool hasExtent = false; // false if the header could not be read
		double xmin = 0, xmax = 0, ymin = 0, ymax = 0; // in the output coordinate system
		std::string message;

		// true for a file that should have been used and was not, or not fully
		bool isProblem() const {
			return status == InputFileStatus::Damaged || status == InputFileStatus::Unreadable || status == InputFileStatus::Failed;
		}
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

		// The errors logged since the last reset
		std::vector<std::string> errorMessages() const;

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

		// Input files: the first entries are the files of lasExtents(), in the same order;
		// files refused when their headers were read follow.
		void initInputFiles(std::vector<InputFileRecord> files);
		void setInputFileStatus(size_t index, InputFileStatus status, uint64_t pointsRead = 0, const std::string& message = "");
		std::vector<InputFileRecord> inputFiles() const;

		// Counts outputs that could not be written, so that the run does not report success
		void countOutputFailure(const std::string& what);
		size_t outputFailureCount() const;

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

		std::vector<InputFileRecord> _inputFiles;
		size_t _nOutputFailures = 0;
	};
}

#endif