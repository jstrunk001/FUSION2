#include"RunFolder.hpp"

#include<algorithm>
#include<charconv>
#include<chrono>
#include<cmath>
#include<cstdio>
#include<cstring>
#include<ctime>

#include<cpl_error.h>
#include<cpl_json.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include<windows.h>
#endif

namespace lazuli {

	namespace {
		constexpr uint32_t noRows = UINT32_MAX;
		constexpr int knownFormatVersion = 1;
		constexpr size_t readChunk = 4 * 1024 * 1024;
		constexpr size_t fingerprintBytes = 256;

		std::string toLower(std::string s) {
			for (char& c : s) {
				if (c >= 'A' && c <= 'Z') {
					c = (char)(c - 'A' + 'a');
				}
			}
			return s;
		}

		//a handle that lets the writing program append, rename, and replace the file while it is open here
		class SharedReadHandle {
		public:
			explicit SharedReadHandle(const std::filesystem::path& path) {
				_handle = CreateFileW(path.c_str(), GENERIC_READ,
					FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
					FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
				if (_handle == INVALID_HANDLE_VALUE) {
					DWORD error = GetLastError();
					_missing = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
				}
			}
			~SharedReadHandle() {
				if (_handle != INVALID_HANDLE_VALUE) {
					CloseHandle(_handle);
				}
			}
			SharedReadHandle(const SharedReadHandle&) = delete;
			SharedReadHandle& operator=(const SharedReadHandle&) = delete;

			bool isOpen() const { return _handle != INVALID_HANDLE_VALUE; }
			bool isMissing() const { return _missing; }

			bool sizeAndTime(uint64_t& size, uint64_t& modified) const {
				BY_HANDLE_FILE_INFORMATION info{};
				if (!GetFileInformationByHandle(_handle, &info)) {
					return false;
				}
				size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
				modified = ((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
				return true;
			}

			//reads up to count bytes at offset. out holds what was read, which can be less.
			bool readAt(uint64_t offset, size_t count, std::string& out) const {
				out.clear();
				LARGE_INTEGER where{};
				where.QuadPart = (LONGLONG)offset;
				if (!SetFilePointerEx(_handle, where, nullptr, FILE_BEGIN)) {
					return false;
				}
				out.resize(count);
				size_t total = 0;
				while (total < count) {
					DWORD got = 0;
					DWORD want = (DWORD)std::min<size_t>(count - total, 64 * 1024 * 1024);
					if (!ReadFile(_handle, out.data() + total, want, &got, nullptr)) {
						out.clear();
						return false;
					}
					if (got == 0) {
						break;
					}
					total += got;
				}
				out.resize(total);
				return true;
			}

		private:
			HANDLE _handle = INVALID_HANDLE_VALUE;
			bool _missing = false;
		};

		template<class T>
		bool parseNumber(const std::string& s, T& out) {
			const char* begin = s.data();
			const char* end = begin + s.size();
			while (begin < end && *begin == ' ') {
				++begin;
			}
			auto result = std::from_chars(begin, end, out);
			return result.ec == std::errc() && begin != end;
		}

		//"2026-12-31T20:15:02" to 20261231201502, or 0
		int64_t timestampNumber(const std::string& s) {
			int64_t out = 0;
			int digits = 0;
			for (char c : s) {
				if (c >= '0' && c <= '9' && digits < 14) {
					out = out * 10 + (c - '0');
					digits++;
				}
			}
			return digits == 14 ? out : 0;
		}

		int columnOf(const std::vector<std::string>& header, const char* name) {
			for (size_t i = 0; i < header.size(); ++i) {
				if (header[i] == name) {
					return (int)i;
				}
			}
			return -1;
		}

		const std::string& fieldAt(const std::vector<std::string>& fields, int column) {
			static const std::string empty;
			return column >= 0 && column < (int)fields.size() ? fields[column] : empty;
		}

		bool parseStatus(const std::string& s, RunTileStatus& out) {
			if (s == "running") { out = RunTileStatus::running; return true; }
			if (s == "done") { out = RunTileStatus::done; return true; }
			if (s == "no_data") { out = RunTileStatus::noData; return true; }
			if (s == "failed") { out = RunTileStatus::failed; return true; }
			return false;
		}

		RunState parseState(const std::string& s) {
			if (s == "planned") { return RunState::planned; }
			if (s == "running") { return RunState::running; }
			if (s == "finished") { return RunState::finished; }
			if (s == "finished_with_failures") { return RunState::finishedWithFailures; }
			if (s == "stopped") { return RunState::stopped; }
			return RunState::unknown;
		}

		void dropByteOrderMark(std::string& s) {
			if (s.size() >= 3 && s.compare(0, 3, "\xEF\xBB\xBF") == 0) {
				s.erase(0, 3);
			}
		}

		std::string jsonText(const CPLJSONObject& value) {
			switch (value.GetType()) {
			case CPLJSONObject::Type::Null:
			case CPLJSONObject::Type::Unknown:
				return "";
			case CPLJSONObject::Type::String:
				return value.ToString();
			case CPLJSONObject::Type::Boolean:
				return value.ToBool() ? "true" : "false";
			default:
				return value.Format(CPLJSONObject::PrettyFormat::Plain);
			}
		}

		std::vector<std::string> jsonList(const CPLJSONObject& root, const char* name) {
			std::vector<std::string> out;
			CPLJSONObject value = root.GetObj(name);
			if (!value.IsValid() || value.GetType() != CPLJSONObject::Type::Array) {
				return out;
			}
			CPLJSONArray list = value.ToArray();
			for (int i = 0; i < list.Size(); ++i) {
				out.push_back(jsonText(list[i]));
			}
			return out;
		}

		bool parseRunInfo(std::string text, RunInfo& info) {
			dropByteOrderMark(text);
			CPLJSONDocument doc;
			CPLPushErrorHandler(CPLQuietErrorHandler);
			bool loaded = doc.LoadMemory(text);
			CPLPopErrorHandler();
			CPLErrorReset();
			if (!loaded) {
				return false;
			}
			CPLJSONObject root = doc.GetRoot();
			if (!root.IsValid() || root.GetType() != CPLJSONObject::Type::Object) {
				return false;
			}
			auto textOf = [&](const char* name) {
				CPLJSONObject value = root.GetObj(name);
				return value.IsValid() ? jsonText(value) : std::string();
			};
			info = RunInfo();
			parseNumber(textOf("format_version"), info.formatVersion);
			info.engine = textOf("engine");
			info.engineVersion = textOf("engine_version");
			info.stateText = textOf("state");
			info.state = parseState(info.stateText);
			parseNumber(textOf("process_id"), info.processId);
			info.computer = textOf("computer");
			info.startedAt = textOf("started_at");
			info.updatedAt = textOf("updated_at");
			info.command = jsonList(root, "command");
			info.stages = jsonList(root, "stages");
			info.crsWkt = textOf("crs_wkt");
			CPLJSONObject settings = root.GetObj("settings");
			if (settings.IsValid() && settings.GetType() == CPLJSONObject::Type::Object) {
				for (const CPLJSONObject& child : settings.GetChildren()) {
					info.settings.emplace_back(child.GetName(), jsonText(child));
				}
			}
			CPLJSONObject grid = root.GetObj("grid");
			if (grid.IsValid() && grid.GetType() == CPLJSONObject::Type::Object) {
				info.grid.minX = grid.GetDouble("min_x", 0);
				info.grid.minY = grid.GetDouble("min_y", 0);
				info.grid.maxX = grid.GetDouble("max_x", 0);
				info.grid.maxY = grid.GetDouble("max_y", 0);
				info.grid.tileSizeX = grid.GetDouble("tile_size_x", 0);
				info.grid.tileSizeY = grid.GetDouble("tile_size_y", 0);
				info.grid.buffer = grid.GetDouble("buffer", 0);
				info.grid.fixedTiles = grid.GetBool("fixed_tiles", false);
			}
			return true;
		}
	}

	std::filesystem::path pathFromUtf8(const std::string& utf8)
	{
		if (utf8.empty()) {
			return {};
		}
		int size = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
		std::wstring wide(size, L'\0');
		MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), wide.data(), size);
		return wide;
	}

	std::string pathToUtf8(const std::filesystem::path& path)
	{
		const std::wstring& wide = path.native();
		if (wide.empty()) {
			return {};
		}
		int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), nullptr, 0, nullptr, nullptr);
		std::string utf8(size, '\0');
		WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), utf8.data(), size, nullptr, nullptr);
		return utf8;
	}

	const char* runTileStatusName(RunTileStatus status)
	{
		switch (status) {
		case RunTileStatus::running: return "Running";
		case RunTileStatus::done: return "Done";
		case RunTileStatus::noData: return "No data";
		case RunTileStatus::failed: return "Failed";
		default: return "Not started";
		}
	}

	std::optional<double> localSeconds(const std::string& timestamp)
	{
		int y, mo, d, h, mi, s;
		if (sscanf_s(timestamp.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) {
			return std::nullopt;
		}
		std::tm tm{};
		tm.tm_year = y - 1900;
		tm.tm_mon = mo - 1;
		tm.tm_mday = d;
		tm.tm_hour = h;
		tm.tm_min = mi;
		tm.tm_sec = s;
		tm.tm_isdst = -1;
		std::time_t t = std::mktime(&tm);
		if (t == (std::time_t)-1) {
			return std::nullopt;
		}
		return (double)t;
	}

	double localSecondsNow()
	{
		using namespace std::chrono;
		return duration<double>(system_clock::now().time_since_epoch()).count();
	}

	std::string describeDuration(double seconds)
	{
		if (!(seconds >= 0)) {
			return "unknown";
		}
		if (seconds < 60) {
			return "less than a minute";
		}
		char buffer[64];
		long long minutes = std::llround(seconds / 60.);
		if (minutes < 60) {
			std::snprintf(buffer, sizeof(buffer), "about %lld min", minutes);
		}
		else if (minutes < 48 * 60) {
			std::snprintf(buffer, sizeof(buffer), "about %lld h %lld min", minutes / 60, minutes % 60);
		}
		else {
			std::snprintf(buffer, sizeof(buffer), "about %.1f days", (double)minutes / (24. * 60.));
		}
		return buffer;
	}

	bool RunProcessChecker::isThisComputer(const std::string& computer) const
	{
		std::string wanted = toLower(computer);
		for (COMPUTER_NAME_FORMAT format : { ComputerNameNetBIOS, ComputerNameDnsHostname,
			ComputerNamePhysicalDnsHostname, ComputerNameDnsFullyQualified }) {
			wchar_t name[256];
			DWORD size = 256;
			if (GetComputerNameExW(format, name, &size) &&
				toLower(pathToUtf8(std::filesystem::path(std::wstring(name, size)))) == wanted) {
				return true;
			}
		}
		return false;
	}

	bool RunProcessChecker::processExists(uint32_t processId, const std::string& startedAt) const
	{
		if (processId == 0) {
			return false;
		}
		HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, processId);
		if (!process) {
			//a process this user may not look at still exists
			return GetLastError() == ERROR_ACCESS_DENIED;
		}
		bool exists = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
		if (exists) {
			//Windows gives the numbers of ended processes to new ones. A process that began after the run did
			//is a different program.
			FILETIME created{}, exited{}, kernel{}, user{};
			std::optional<double> runStart = localSeconds(startedAt);
			if (runStart && GetProcessTimes(process, &created, &exited, &kernel, &user)) {
				uint64_t ticks = ((uint64_t)created.dwHighDateTime << 32) | created.dwLowDateTime;
				double createdSeconds = (double)ticks / 1e7 - 11644473600.;
				double late = createdSeconds - *runStart;
				//the local hour that repeats when daylight saving time ends can read as an hour off
				bool repeatedHour = std::abs(late - 3600.) < 5.;
				if (late > 5. && !repeatedHour) {
					exists = false;
				}
			}
		}
		CloseHandle(process);
		return exists;
	}

	RunProcessStatus runProcessStatus(const RunInfo& info, const RunProcessChecker& checker)
	{
		if (info.state != RunState::running) {
			return RunProcessStatus::notRunning;
		}
		if (!info.computer.empty() && !checker.isThisComputer(info.computer)) {
			return RunProcessStatus::otherComputer;
		}
		return checker.processExists(info.processId, info.startedAt) ? RunProcessStatus::alive : RunProcessStatus::crashed;
	}

	void CsvAppendParser::feed(const char* data, size_t size)
	{
		_text.append(data, size);
	}

	void CsvAppendParser::compact()
	{
		_text.erase(0, _pos);
		_pos = 0;
	}

	bool CsvAppendParser::next(std::vector<std::string>& fields)
	{
		return next(fields, [](const std::vector<std::string>&) { return false; });
	}

	bool CsvAppendParser::_hasWholeLine(size_t begin, size_t& lineEnd) const
	{
		size_t found = _text.find('\n', begin);
		if (found == std::string::npos) {
			return false;
		}
		lineEnd = found + 1;
		return true;
	}

	CsvAppendParser::Parse CsvAppendParser::_parseAt(size_t begin, bool singleLine, std::vector<std::string>& fields, size_t& end) const
	{
		fields.clear();
		fields.emplace_back();
		bool quoted = false;
		for (size_t i = begin; i < _text.size(); ++i) {
			char c = _text[i];
			if (quoted) {
				if (c == '"') {
					if (i + 1 < _text.size() && _text[i + 1] == '"') {
						fields.back().push_back('"');
						++i;
					}
					else {
						quoted = false;
					}
				}
				else if (c == '\n' && singleLine) {
					return Parse::openQuote;
				}
				else {
					fields.back().push_back(c);
				}
			}
			else if (c == '"' && fields.back().empty()) {
				quoted = true;
			}
			else if (c == ',') {
				fields.emplace_back();
			}
			else if (c == '\n') {
				if (!fields.back().empty() && fields.back().back() == '\r') {
					fields.back().pop_back();
				}
				end = i + 1;
				return Parse::complete;
			}
			else {
				fields.back().push_back(c);
			}
		}
		return quoted ? Parse::openQuote : Parse::unfinished;
	}

	RunFolderReader::RunFolderReader(const std::filesystem::path& processingFolder, std::shared_ptr<const RunProcessChecker> checker)
		: _folder(processingFolder), _checker(checker ? checker : std::make_shared<RunProcessChecker>())
	{
	}

	RunFolderReader::ReadResult RunFolderReader::_readWhole(const std::filesystem::path& path, std::string& out, FileMark& mark)
	{
		SharedReadHandle file{ path };
		if (!file.isOpen()) {
			return file.isMissing() ? ReadResult::missing : ReadResult::busy;
		}
		FileMark found;
		found.exists = true;
		if (!file.sizeAndTime(found.size, found.modified) || !file.readAt(0, (size_t)found.size, out)) {
			return ReadResult::busy;
		}
		mark = found;
		return ReadResult::ok;
	}

	RunFolderReader::FileMark RunFolderReader::_markOf(const std::filesystem::path& path)
	{
		//the folder's own listing can lag behind a file that another program holds open, so ask the file itself
		SharedReadHandle file{ path };
		FileMark mark;
		if (file.isOpen() && file.sizeAndTime(mark.size, mark.modified)) {
			mark.exists = true;
			return mark;
		}
		mark = FileMark();
		mark.exists = !file.isMissing();
		return mark;
	}

	bool RunFolderReader::_pollRunInfo()
	{
		std::filesystem::path path = _folder / "run_info.json";
		FileMark now = _markOf(path);
		if (now == _infoMark) {
			return false;
		}
		if (!now.exists) {
			_infoMark = now;
			_hasInfo = false;
			_infoUnreadable = false;
			_info = RunInfo();
			return true;
		}
		std::string text;
		FileMark mark;
		if (_readWhole(path, text, mark) != ReadResult::ok) {
			return false; //locked for a moment; keep what is known and try again on the next poll
		}
		_bytesRead += text.size();
		_infoMark = mark;
		RunInfo info;
		if (!parseRunInfo(std::move(text), info)) {
			_infoUnreadable = true;
			return true;
		}
		_infoUnreadable = false;
		_hasInfo = true;
		_info = std::move(info);
		return true;
	}

	bool RunFolderReader::_pollTiles()
	{
		std::filesystem::path path = _folder / "tiles.csv";
		FileMark now = _markOf(path);
		if (now == _tilesMark) {
			return false;
		}
		if (!now.exists) {
			_tilesMark = now;
			_hasPlannedTiles = false;
			_plannedTiles.clear();
			_layoutStale = true;
			return true;
		}
		std::string text;
		FileMark mark;
		if (_readWhole(path, text, mark) != ReadResult::ok) {
			return false;
		}
		_bytesRead += text.size();
		_tilesMark = mark;
		_layoutStale = true;
		dropByteOrderMark(text);

		CsvAppendParser parser;
		parser.feed(text.data(), text.size());
		std::vector<std::string> fields;
		_plannedTiles.clear();
		_hasPlannedTiles = false;
		if (!parser.next(fields)) {
			return true;
		}
		int cName = columnOf(fields, "tile");
		int cols[4] = { columnOf(fields, "min_x"), columnOf(fields, "min_y"), columnOf(fields, "max_x"), columnOf(fields, "max_y") };
		if (cName < 0) {
			return true;
		}
		_hasPlannedTiles = true;
		while (parser.next(fields)) {
			RunTileLayout tile;
			tile.name = fieldAt(fields, cName);
			if (tile.name.empty()) {
				continue;
			}
			double* values[4] = { &tile.minX, &tile.minY, &tile.maxX, &tile.maxY };
			tile.hasExtent = true;
			for (int i = 0; i < 4; ++i) {
				tile.hasExtent = parseNumber(fieldAt(fields, cols[i]), *values[i]) && tile.hasExtent;
			}
			_plannedTiles.push_back(std::move(tile));
		}
		return true;
	}

	template<class ONRESET, class ONROWS>
	bool RunFolderReader::_pollGrowing(const std::filesystem::path& path, GrowingFile& file, ONRESET onReset, ONROWS onRows)
	{
		auto startOver = [&]() {
			file = GrowingFile();
			onReset();
		};

		SharedReadHandle handle{ path };
		if (handle.isMissing()) {
			//a file can be missing for an instant while it is being replaced, so wait for a second look
			if (!file.mark.exists || ++file.missingPolls < 2) {
				return false;
			}
			startOver();
			return true;
		}
		file.missingPolls = 0;
		FileMark now;
		now.exists = true;
		if (!handle.isOpen() || !handle.sizeAndTime(now.size, now.modified)) {
			return false; //locked for a moment
		}
		if (now == file.mark && file.offset == now.size) {
			return false;
		}

		bool changed = false;
		std::string chunk;
		if (file.offset > 0) {
			//a shorter file, or different text where it was read before, means the run was started over
			bool replaced = now.size < file.offset;
			if (!replaced) {
				if (!handle.readAt(0, file.head.size(), chunk)) {
					return false;
				}
				replaced = chunk != file.head;
			}
			if (!replaced) {
				if (!handle.readAt(file.offset - file.tail.size(), file.tail.size(), chunk)) {
					return false;
				}
				replaced = chunk != file.tail;
			}
			if (replaced) {
				startOver();
				changed = true;
			}
		}

		while (file.offset < now.size) {
			size_t want = (size_t)std::min<uint64_t>(readChunk, now.size - file.offset);
			if (!handle.readAt(file.offset, want, chunk) || chunk.empty()) {
				break;
			}
			if (file.head.size() < fingerprintBytes) {
				file.head.append(chunk, 0, fingerprintBytes - file.head.size());
			}
			file.tail.append(chunk.size() > fingerprintBytes ? chunk.substr(chunk.size() - fingerprintBytes) : chunk);
			if (file.tail.size() > fingerprintBytes) {
				file.tail.erase(0, file.tail.size() - fingerprintBytes);
			}
			size_t skip = file.offset == 0 && chunk.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
			file.offset += chunk.size();
			_bytesRead += chunk.size();
			file.parser.feed(chunk.data() + skip, chunk.size() - skip);
			if (file.header.empty() && !file.parser.next(file.header)) {
				continue;
			}
			onRows(file);
			file.parser.compact();
			changed = true;
		}
		file.mark = now;
		return changed;
	}

	int16_t RunFolderReader::_stageIndex(const std::string& name)
	{
		for (size_t i = 0; i < _stageNames.size(); ++i) {
			if (_stageNames[i] == name) {
				return (int16_t)i;
			}
		}
		if (_stageNames.size() >= INT16_MAX) {
			return -1;
		}
		_stageNames.push_back(name);
		return (int16_t)(_stageNames.size() - 1);
	}

	uint32_t RunFolderReader::_tileRowsIndex(const std::string& name)
	{
		auto [it, added] = _rowsByName.try_emplace(name, (uint32_t)_rows.size());
		if (added) {
			_rows.emplace_back();
			_rows.back().name = name;
			_layoutStale = true;
		}
		return it->second;
	}

	bool RunFolderReader::_pollState()
	{
		auto onReset = [&]() {
			_hasState = false;
			_stateColumnsMissing = false;
			_malformedRows = 0;
			_rows.clear();
			_rowsByName.clear();
			_stageNames.clear();
			_layoutStale = true;
		};
		auto onRows = [&](GrowingFile& file) {
			const std::vector<std::string>& header = file.header;
			const int cTile = columnOf(header, "tile");
			const int cStage = columnOf(header, "stage");
			const int cStatus = columnOf(header, "status");
			const int cExit = columnOf(header, "exit_code");
			const int cStarted = columnOf(header, "started_at");
			const int cFinished = columnOf(header, "finished_at");
			const int cMessage = columnOf(header, "message");
			_hasState = true;
			_stateColumnsMissing = false;
			for (const char* name : { "tile", "stage", "status", "output_path", "exit_code", "started_at", "finished_at",
				"settings_key", "input_key", "message" }) {
				_stateColumnsMissing = _stateColumnsMissing || columnOf(header, name) < 0;
			}
			if (_stateColumnsMissing) {
				return;
			}

			auto isRow = [&](const std::vector<std::string>& fields) {
				RunTileStatus unused;
				return fields.size() == header.size() && parseStatus(fields[cStatus], unused);
			};
			RunTileStatus status = RunTileStatus::pending;
			std::vector<std::string> fields;
			while (file.parser.next(fields, isRow)) {
				if ((fields.size() == 1 && fields[0].empty()) || fields == header) {
					continue;
				}
				if (fields.size() < header.size() || fields[cTile].empty() || fields[cStage].empty() ||
					!parseStatus(fields[cStatus], status)) {
					_malformedRows++;
					continue;
				}
				int16_t stage = _stageIndex(fields[cStage]);
				TileRows& tile = _rows[_tileRowsIndex(fields[cTile])];
				auto it = std::find_if(tile.stages.begin(), tile.stages.end(), [&](const StageRow& r) { return r.stage == stage; });
				if (it == tile.stages.end()) {
					tile.stages.emplace_back();
					it = tile.stages.end() - 1;
				}
				it->stage = stage;
				it->status = status;
				it->exitCode = 0;
				parseNumber(fieldAt(fields, cExit), it->exitCode);
				it->startedAt = timestampNumber(fieldAt(fields, cStarted));
				it->finishedAt = timestampNumber(fieldAt(fields, cFinished));
				it->message = fieldAt(fields, cMessage);
			}
		};
		return _pollGrowing(_folder / "pipeline_state.csv", _stateFile, onReset, onRows);
	}

	bool RunFolderReader::_pollInputs()
	{
		auto onReset = [&]() {
			_inputs.clear();
			_inputsByPath.clear();
		};
		auto onRows = [&](GrowingFile& file) {
			const std::vector<std::string>& header = file.header;
			const int cPath = columnOf(header, "path");
			const int cStatus = columnOf(header, "status");
			const int cExpected = columnOf(header, "points_expected");
			const int cRead = columnOf(header, "points_read");
			const int cMessage = columnOf(header, "message");
			if (cPath < 0 || cStatus < 0) {
				return;
			}
			auto isStatus = [](const std::string& s) { return s == "ok" || s == "damaged" || s == "unreadable"; };
			auto isRow = [&](const std::vector<std::string>& fields) {
				return fields.size() == header.size() && isStatus(fields[cStatus]);
			};
			std::vector<std::string> fields;
			while (file.parser.next(fields, isRow)) {
				if (fields.size() < header.size() || fields[cPath].empty() || !isStatus(fields[cStatus])) {
					continue;
				}
				auto [it, added] = _inputsByPath.try_emplace(fields[cPath], (uint32_t)_inputs.size());
				if (added) {
					_inputs.emplace_back();
				}
				RunInputFile& input = _inputs[it->second];
				input = RunInputFile();
				input.path = fields[cPath];
				input.status = fields[cStatus];
				parseNumber(fieldAt(fields, cExpected), input.pointsExpected);
				parseNumber(fieldAt(fields, cRead), input.pointsRead);
				input.message = fieldAt(fields, cMessage);
			}
		};
		return _pollGrowing(_folder / "input_files.csv", _inputFile, onReset, onRows);
	}

	void RunFolderReader::_rebuildLayout()
	{
		//a new row for a tile changes only which rows belong to which tile, not where the tiles are
		bool samePlaces = _layout && _layout->size() == _plannedTiles.size();
		for (size_t i = 0; samePlaces && i < _plannedTiles.size(); ++i) {
			const RunTileLayout& a = (*_layout)[i];
			const RunTileLayout& b = _plannedTiles[i];
			samePlaces = a.name == b.name && a.hasExtent == b.hasExtent && a.minX == b.minX && a.minY == b.minY &&
				a.maxX == b.maxX && a.maxY == b.maxY;
		}
		if (!samePlaces) {
			_layout = std::make_shared<std::vector<RunTileLayout>>(_plannedTiles);
		}
		_layoutRows.clear();
		_layoutRows.reserve(_plannedTiles.size());
		for (const RunTileLayout& tile : _plannedTiles) {
			auto it = _rowsByName.find(tile.name);
			_layoutRows.push_back(it == _rowsByName.end() ? noRows : it->second);
		}
		_layoutStale = false;
	}

	RunTileDetail RunFolderReader::_tileDetail(const TileRows& rows, int64_t runStart, bool runIsActive,
		const std::vector<int16_t>& chain, int16_t clipStage) const
	{
		const StageRow* failed = nullptr;
		const StageRow* running = nullptr;
		const StageRow* noData = nullptr;
		const StageRow* lastDone = nullptr;
		size_t nDone = 0;
		for (const StageRow& row : rows.stages) {
			//a stage that is no longer in the chain says nothing about this run. "clip" is the preparation step
			//FUSION2 records ahead of the first stage.
			bool inChain = std::find(chain.begin(), chain.end(), row.stage) != chain.end();
			if (!inChain && row.stage != clipStage) {
				continue;
			}
			switch (row.status) {
			case RunTileStatus::failed:
				failed = &row;
				break;
			case RunTileStatus::running:
				//a row left behind by a process that is gone, or by an earlier one that was resumed, does not count
				if (runIsActive && (row.startedAt == 0 || row.startedAt >= runStart)) {
					running = &row;
				}
				break;
			case RunTileStatus::noData:
				if (row.stage == clipStage || (chain.size() && row.stage == chain.front())) {
					noData = &row;
				}
				break;
			case RunTileStatus::done:
				if (inChain) {
					nDone++;
				}
				lastDone = &row;
				break;
			default:
				break;
			}
		}

		const StageRow* source = lastDone;
		RunTileDetail out;
		if (failed) {
			out.status = RunTileStatus::failed;
			source = failed;
		}
		else if (running) {
			out.status = RunTileStatus::running;
			source = running;
		}
		else if (noData) {
			out.status = RunTileStatus::noData;
			source = noData;
		}
		else if (chain.size() && nDone == chain.size()) {
			out.status = RunTileStatus::done;
		}
		if (source) {
			out.stage = source->stage;
			out.exitCode = source->exitCode;
			out.message = source->message;
		}
		return out;
	}

	std::shared_ptr<RunSnapshot> RunFolderReader::_makeSnapshot(double now, RunProcessStatus processStatus)
	{
		auto out = std::make_shared<RunSnapshot>();
		out->folder = _folder;
		std::error_code ec;
		out->folderExists = std::filesystem::is_directory(_folder, ec);
		out->hasRunInfo = _hasInfo;
		out->hasState = _hasState;
		out->info = _info;
		out->processStatus = processStatus;
		if (_hasState && _stateColumnsMissing) {
			out->cannotRead = "pipeline_state.csv does not have the expected columns";
		}
		else if (_hasInfo && _info.formatVersion != knownFormatVersion) {
			out->cannotRead = "run_info.json has format version " + std::to_string(_info.formatVersion) + ", and this program reads version " +
				std::to_string(knownFormatVersion);
		}
		else if (!_hasInfo && _infoUnreadable) {
			out->cannotRead = "run_info.json is not complete";
		}
		else if (!_hasInfo && _hasState) {
			out->cannotRead = "run_info.json is missing";
		}
		if (out->cannotRead.size()) {
			out->tiles = std::make_shared<std::vector<RunTileLayout>>();
			return out;
		}
		out->malformedRows = _malformedRows + _stateFile.parser.cutShortLines();

		if (_layoutStale || !_layout) {
			_rebuildLayout();
		}
		out->tiles = _layout;

		//1. the stages that count toward a tile's status
		std::vector<int16_t> chain;
		for (const std::string& stage : _info.stages) {
			chain.push_back(_stageIndex(stage));
		}
		int16_t clipStage = -2;
		for (size_t i = 0; i < _stageNames.size(); ++i) {
			if (_stageNames[i] == "clip" && std::find(chain.begin(), chain.end(), (int16_t)i) == chain.end()) {
				clipStage = (int16_t)i;
			}
		}

		//2. the status of each tile
		const bool active = processStatus == RunProcessStatus::alive || processStatus == RunProcessStatus::otherComputer;
		const int64_t runStart = timestampNumber(_info.startedAt);
		RunCounts& counts = out->counts;
		counts.total = _layout->size();
		out->details.resize(counts.total);
		size_t finishedInThisRun = 0;
		for (size_t i = 0; i < counts.total; ++i) {
			if (_layoutRows[i] == noRows) {
				counts.pending++;
				continue;
			}
			const TileRows& rows = _rows[_layoutRows[i]];
			RunTileDetail& detail = out->details[i];
			detail = _tileDetail(rows, runStart, active, chain, clipStage);
			bool finished = true;
			switch (detail.status) {
			case RunTileStatus::running: counts.running++; finished = false; break;
			case RunTileStatus::done: counts.done++; break;
			case RunTileStatus::noData: counts.noData++; break;
			case RunTileStatus::failed:
				counts.failed++;
				out->failedTiles.push_back((uint32_t)i);
				break;
			default: counts.pending++; finished = false; break;
			}
			if (finished) {
				int64_t last = 0;
				for (const StageRow& row : rows.stages) {
					last = std::max(last, row.finishedAt);
				}
				if (last >= runStart && last > 0) {
					finishedInThisRun++;
				}
			}
		}
		out->stageNames = _stageNames;
		if (counts.total) {
			out->percentDone = 100. * (double)(counts.done + counts.noData) / (double)counts.total;
		}

		//3. time left, from the tiles finished since this run started. Tiles kept from an earlier run took no time.
		std::optional<double> started = localSeconds(_info.startedAt);
		if (active && started && finishedInThisRun >= 3 && now - *started >= 5.) {
			double perTile = (now - *started) / (double)finishedInThisRun;
			out->secondsLeft = perTile * (double)(counts.pending + counts.running);
		}

		//4. input files that could not be read in full
		out->inputFilesRead = _inputs.size();
		for (const RunInputFile& input : _inputs) {
			if (input.status != "ok") {
				out->badInputFiles.push_back(input);
			}
		}

		//5. problems with the files themselves
		if (_infoUnreadable) {
			out->notes.push_back("run_info.json cannot be read. What is shown may be out of date.");
		}
		if (_hasInfo && !_hasPlannedTiles) {
			out->notes.push_back("tiles.csv is missing, so the tiles cannot be shown or counted.");
		}
		return out;
	}

	std::shared_ptr<const RunSnapshot> RunFolderReader::poll(std::optional<double> now)
	{
		bool changed = !_last;
		changed = _pollRunInfo() || changed;
		changed = _pollTiles() || changed;
		changed = _pollState() || changed;
		changed = _pollInputs() || changed;
		RunProcessStatus processStatus = _hasInfo ? runProcessStatus(_info, *_checker) : RunProcessStatus::notRunning;
		changed = changed || processStatus != _last->processStatus;
		if (!changed) {
			return _last;
		}
		_last = _makeSnapshot(now.value_or(localSecondsNow()), processStatus);
		return _last;
	}

	RunFolderWatcher::RunFolderWatcher(std::shared_ptr<const RunProcessChecker> checker, int intervalMs)
		: _checker(checker), _intervalMs(intervalMs)
	{
	}

	RunFolderWatcher::~RunFolderWatcher()
	{
		{
			std::lock_guard<std::mutex> lock{ _mutex };
			_quit = true;
		}
		_wake.notify_all();
		if (_thread.joinable()) {
			_thread.join();
		}
	}

	void RunFolderWatcher::watch(const std::filesystem::path& processingFolder)
	{
		{
			std::lock_guard<std::mutex> lock{ _mutex };
			if (processingFolder == _folder) {
				return;
			}
			_folder = processingFolder;
			_folderVersion++;
			_snapshot.reset();
			if (!_thread.joinable()) {
				_thread = std::thread([this] { _loop(); });
			}
		}
		_wake.notify_all();
	}

	std::filesystem::path RunFolderWatcher::folder() const
	{
		std::lock_guard<std::mutex> lock{ _mutex };
		return _folder;
	}

	void RunFolderWatcher::pollSoon()
	{
		{
			std::lock_guard<std::mutex> lock{ _mutex };
			_pollNow = true;
		}
		_wake.notify_all();
	}

	std::shared_ptr<const RunSnapshot> RunFolderWatcher::snapshot() const
	{
		std::lock_guard<std::mutex> lock{ _mutex };
		return _snapshot;
	}

	void RunFolderWatcher::_loop()
	{
		std::unique_ptr<RunFolderReader> reader;
		uint64_t readerVersion = 0;
		std::unique_lock<std::mutex> lock{ _mutex };
		while (!_quit) {
			if (readerVersion != _folderVersion || (!reader && !_folder.empty())) {
				readerVersion = _folderVersion;
				reader = _folder.empty() ? nullptr : std::make_unique<RunFolderReader>(_folder, _checker);
			}
			_pollNow = false;
			if (reader) {
				lock.unlock();
				std::shared_ptr<const RunSnapshot> fresh;
				try {
					fresh = reader->poll();
				}
				catch (const std::exception&) {
					//for example out of memory on a huge file; start over on the next poll
					reader.reset();
				}
				lock.lock();
				if (fresh && readerVersion == _folderVersion) {
					_snapshot = fresh;
				}
			}
			_wake.wait_for(lock, std::chrono::milliseconds(_intervalMs),
				[&] { return _quit || _pollNow || readerVersion != _folderVersion; });
		}
	}

	std::optional<RunInfo> readRunInfo(const std::filesystem::path& processingFolder)
	{
		SharedReadHandle file{ processingFolder / "run_info.json" };
		uint64_t size = 0, modified = 0;
		std::string text;
		RunInfo info;
		if (!file.isOpen() || !file.sizeAndTime(size, modified) || !file.readAt(0, (size_t)size, text) ||
			!parseRunInfo(std::move(text), info)) {
			return std::nullopt;
		}
		return info;
	}

	std::filesystem::path findProcessingFolder(const std::filesystem::path& picked)
	{
		std::error_code ec;
		for (const std::filesystem::path& candidate : { picked, picked / "_processing" }) {
			if (std::filesystem::exists(candidate / "run_info.json", ec) ||
				std::filesystem::exists(candidate / "pipeline_state.csv", ec)) {
				return candidate;
			}
		}
		return {};
	}
}
