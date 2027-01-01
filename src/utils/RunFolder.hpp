#pragma once
#ifndef LP_RUNFOLDER_H
#define LP_RUNFOLDER_H

// Reads the progress files that FUSION2's pipeline program and Lazuli block runs write
// (docs/run_folder_format.md). Nothing here draws anything or needs the program doing the
// run to be reachable: everything comes from the files.

#include<condition_variable>
#include<cstdint>
#include<filesystem>
#include<memory>
#include<mutex>
#include<optional>
#include<string>
#include<thread>
#include<unordered_map>
#include<utility>
#include<vector>

namespace lazuli {

	//text in this program's own interface is UTF-8, which std::filesystem::path does not assume on Windows
	std::filesystem::path pathFromUtf8(const std::string& utf8);
	std::string pathToUtf8(const std::filesystem::path& path);

	enum class RunTileStatus : uint8_t { pending, running, done, noData, failed };
	const char* runTileStatusName(RunTileStatus status);

	enum class RunState { unknown, planned, running, finished, finishedWithFailures, stopped };

	//whether the process that is doing (or did) the run still exists
	enum class RunProcessStatus {
		notRunning,    //the run says it is not running
		alive,         //the run says it is running, and its process exists
		crashed,       //the run says it is running, but its process is gone
		otherComputer  //the run says it is running on another computer, which cannot be checked from here
	};

	struct RunGrid {
		double minX = 0, minY = 0, maxX = 0, maxY = 0;
		double tileSizeX = 0, tileSizeY = 0, buffer = 0;
		bool fixedTiles = false;
	};

	//the contents of run_info.json
	struct RunInfo {
		int formatVersion = 0;
		std::string engine;
		std::string engineVersion;
		RunState state = RunState::unknown;
		std::string stateText;
		uint32_t processId = 0;
		std::string computer;
		std::string startedAt;
		std::string updatedAt;
		std::vector<std::string> command;
		std::vector<std::string> stages;
		std::vector<std::pair<std::string, std::string>> settings;
		RunGrid grid;
		std::string crsWkt;
	};

	//where a tile is. This does not change while a run is going, so every snapshot points to the same list.
	struct RunTileLayout {
		std::string name;
		double minX = 0, minY = 0, maxX = 0, maxY = 0;
		bool hasExtent = false;
	};

	//what is known about a tile at the time of the snapshot
	struct RunTileDetail {
		RunTileStatus status = RunTileStatus::pending;
		int16_t stage = -1; //index into RunSnapshot::stageNames of the stage the status comes from, or -1
		int exitCode = 0;
		std::string message;
	};

	struct RunInputFile {
		std::string path;
		std::string status;
		int64_t pointsExpected = -1; //-1 when the file does not say
		int64_t pointsRead = -1;
		std::string message;
	};

	struct RunCounts {
		size_t total = 0;
		size_t pending = 0;
		size_t running = 0;
		size_t done = 0;
		size_t noData = 0;
		size_t failed = 0;
	};

	//everything there is to show about a run folder at one moment. Never changed after it is handed out.
	struct RunSnapshot {
		std::filesystem::path folder;
		bool folderExists = false;
		bool hasRunInfo = false;
		bool hasState = false;

		//Set when the folder holds a run that is not in the format this reader knows, with the reason.
		//Nothing else about the run is filled in, and the folder should be left alone.
		std::string cannotRead;

		RunInfo info;
		RunProcessStatus processStatus = RunProcessStatus::notRunning;

		std::shared_ptr<const std::vector<RunTileLayout>> tiles;
		std::vector<RunTileDetail> details; //same length and order as tiles
		std::vector<std::string> stageNames;

		RunCounts counts;
		double percentDone = 0; //tiles that are done or hold no data
		std::optional<double> secondsLeft;

		std::vector<uint32_t> failedTiles; //indices into tiles
		std::vector<RunInputFile> badInputFiles; //damaged or unreadable
		size_t inputFilesRead = 0;

		size_t malformedRows = 0; //rows left out because they were cut short or had an unknown status
		std::vector<std::string> notes; //plain sentences about problems with the files themselves
	};

	//the computer name and process checks, separated so tests can replace them
	class RunProcessChecker {
	public:
		virtual ~RunProcessChecker() = default;
		virtual bool isThisComputer(const std::string& computer) const;
		//startedAt is the run's own start time. A process that began after it only has the same number.
		virtual bool processExists(uint32_t processId, const std::string& startedAt) const;
	};

	//Splits growing CSV text into records, holding back a last line that has no line break yet.
	class CsvAppendParser {
	public:
		void feed(const char* data, size_t size);

		//Takes the next complete record. False when there is none yet.
		bool next(std::vector<std::string>& fields);

		//A crash can cut a line short inside a quoted field. The quote then never closes, and would swallow
		//every later row. looksLikeRow(fields) says whether a line on its own is a whole row; when it is,
		//the unclosed line before it is dropped.
		template<class PREDICATE>
		bool next(std::vector<std::string>& fields, PREDICATE looksLikeRow);

		size_t cutShortLines() const { return _cutShort; }
		//frees text that has been taken already
		void compact();

	private:
		enum class Parse { complete, unfinished, openQuote };
		Parse _parseAt(size_t begin, bool singleLine, std::vector<std::string>& fields, size_t& end) const;
		bool _hasWholeLine(size_t begin, size_t& lineEnd) const;

		std::string _text;
		size_t _pos = 0;
		size_t _cutShort = 0;
	};

	//Reads one run folder. Each poll() reads only what was added since the one before.
	//Not safe to use from two threads at once; RunFolderWatcher handles that.
	class RunFolderReader {
	public:
		explicit RunFolderReader(const std::filesystem::path& processingFolder,
			std::shared_ptr<const RunProcessChecker> checker = nullptr);

		//Returns a new snapshot, or the one from the last poll when nothing has changed.
		//now is the local time in seconds (see localSeconds()), replaceable for tests
		std::shared_ptr<const RunSnapshot> poll(std::optional<double> now = std::nullopt);

		uint64_t bytesRead() const { return _bytesRead; }

	private:
		struct FileMark {
			bool exists = false;
			uint64_t size = 0;
			uint64_t modified = 0;
			bool operator==(const FileMark&) const = default;
		};
		enum class ReadResult { ok, missing, busy };

		//a file that is only added to
		struct GrowingFile {
			CsvAppendParser parser;
			std::vector<std::string> header;
			uint64_t offset = 0;
			std::string head; //the first bytes, and the bytes before offset, used to notice a replaced file
			std::string tail;
			FileMark mark;
			int missingPolls = 0;
		};

		struct StageRow {
			int16_t stage = -1;
			RunTileStatus status = RunTileStatus::pending;
			int exitCode = 0;
			int64_t startedAt = 0; //as the number YYYYMMDDHHMMSS, which sorts in time order
			int64_t finishedAt = 0;
			std::string message;
		};
		struct TileRows {
			std::string name;
			std::vector<StageRow> stages;
		};

		static ReadResult _readWhole(const std::filesystem::path& path, std::string& out, FileMark& mark);
		static FileMark _markOf(const std::filesystem::path& path);

		bool _pollRunInfo();
		bool _pollTiles();
		template<class ONRESET, class ONROWS>
		bool _pollGrowing(const std::filesystem::path& path, GrowingFile& file, ONRESET onReset, ONROWS onRows);
		bool _pollState();
		bool _pollInputs();
		int16_t _stageIndex(const std::string& name);
		uint32_t _tileRowsIndex(const std::string& name);
		void _rebuildLayout();
		RunTileDetail _tileDetail(const TileRows& rows, int64_t runStart, bool runIsActive,
			const std::vector<int16_t>& chain, int16_t clipStage) const;
		std::shared_ptr<RunSnapshot> _makeSnapshot(double now, RunProcessStatus processStatus);

		std::filesystem::path _folder;
		std::shared_ptr<const RunProcessChecker> _checker;

		RunInfo _info;
		bool _hasInfo = false;
		FileMark _infoMark;
		bool _infoUnreadable = false;

		std::vector<RunTileLayout> _plannedTiles;
		bool _hasPlannedTiles = false;
		FileMark _tilesMark;

		GrowingFile _stateFile;
		bool _hasState = false;
		bool _stateColumnsMissing = false;
		size_t _malformedRows = 0;
		std::vector<std::string> _stageNames;
		std::vector<TileRows> _rows;
		std::unordered_map<std::string, uint32_t> _rowsByName;

		GrowingFile _inputFile;
		std::vector<RunInputFile> _inputs;
		std::unordered_map<std::string, uint32_t> _inputsByPath;

		//layout handed out with snapshots, and for each of its tiles the index into _rows (or none)
		std::shared_ptr<const std::vector<RunTileLayout>> _layout;
		std::vector<uint32_t> _layoutRows;
		bool _layoutStale = true;

		std::shared_ptr<const RunSnapshot> _last;
		uint64_t _bytesRead = 0;
	};

	//Polls a run folder about once a second on its own thread, so a slow disk never holds up the interface.
	class RunFolderWatcher {
	public:
		explicit RunFolderWatcher(std::shared_ptr<const RunProcessChecker> checker = nullptr, int intervalMs = 1000);
		~RunFolderWatcher();
		RunFolderWatcher(const RunFolderWatcher&) = delete;
		RunFolderWatcher& operator=(const RunFolderWatcher&) = delete;

		//An empty path stops watching. Watching the folder already being watched does nothing.
		void watch(const std::filesystem::path& processingFolder);
		std::filesystem::path folder() const;
		void pollSoon();

		//The latest complete snapshot, or nullptr before the first one. Never waits for the disk.
		std::shared_ptr<const RunSnapshot> snapshot() const;

	private:
		void _loop();

		std::shared_ptr<const RunProcessChecker> _checker;
		int _intervalMs;
		mutable std::mutex _mutex;
		std::condition_variable _wake;
		std::filesystem::path _folder;
		uint64_t _folderVersion = 0;
		bool _pollNow = false;
		bool _quit = false;
		std::shared_ptr<const RunSnapshot> _snapshot;
		std::thread _thread;
	};

	//Reads only run_info.json. Empty when it is missing or cannot be read.
	std::optional<RunInfo> readRunInfo(const std::filesystem::path& processingFolder);
	RunProcessStatus runProcessStatus(const RunInfo& info, const RunProcessChecker& checker);

	//Given a folder picked by the user, which may be a run's output folder or its processing folder,
	//returns the processing folder. Empty when neither holds a run.
	std::filesystem::path findProcessingFolder(const std::filesystem::path& picked);

	//"YYYY-MM-DDTHH:MM:SS" to seconds, and the current local time on the same scale
	std::optional<double> localSeconds(const std::string& timestamp);
	double localSecondsNow();

	//"about 3 h 20 min", for a time left
	std::string describeDuration(double seconds);

	template<class PREDICATE>
	inline bool CsvAppendParser::next(std::vector<std::string>& fields, PREDICATE looksLikeRow)
	{
		while (true) {
			size_t lineEnd = 0;
			if (!_hasWholeLine(_pos, lineEnd)) {
				return false;
			}
			size_t end = 0;
			if (_parseAt(_pos, true, fields, end) == Parse::complete) {
				_pos = end;
				return true;
			}
			//the quote is still open at the end of this line. Look for a later line that is a row by itself
			//before accepting that the field holds a line break.
			size_t fullEnd = 0;
			std::vector<std::string> full;
			Parse multi = _parseAt(_pos, false, full, fullEnd);
			size_t begin = lineEnd;
			size_t stop = multi == Parse::complete ? fullEnd : _text.size();
			bool dropped = false;
			std::vector<std::string> candidate;
			while (begin < stop && _hasWholeLine(begin, lineEnd)) {
				size_t candidateEnd = 0;
				if (_parseAt(begin, true, candidate, candidateEnd) == Parse::complete && looksLikeRow(candidate)) {
					_pos = begin;
					_cutShort++;
					dropped = true;
					break;
				}
				begin = lineEnd;
			}
			if (dropped) {
				continue;
			}
			if (multi != Parse::complete) {
				return false;
			}
			fields = std::move(full);
			_pos = fullEnd;
			return true;
		}
	}
}

#endif
