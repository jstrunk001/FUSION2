#include"run_pch.hpp"
#include"BlockRunner.hpp"
#include"AllHandlers.hpp"
#include"CsmHandler.hpp"
#include"..\parameters\LazuliParameters.hpp"
#include"..\parameters\LasFileParameter.hpp"
#include"..\utils\LazuliOSSpecific.hpp"
#include"..\build_stamp.hpp"

#include<algorithm>
#include<chrono>
#include<cmath>
#include<cstdint>
#include<ctime>
#include<filesystem>
#include<fstream>
#include<gdal_utils.h>
#include<iomanip>
#include<map>
#include<sstream>
#include<unordered_map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include<windows.h>
#endif

namespace fs = std::filesystem;

namespace lazuli {

	Extent blockReadExtentForWindow(ParameterManager& pm, const GridWindow& window)
	{
		const coord_t metricRes = std::max(pm.metricAlign()->xres(), pm.metricAlign()->yres());
		coord_t buffer = metricRes;
		if (pm.doTopo()) {
			buffer = std::max(buffer, (pm.topoReach() + 1) * metricRes);
		}
		if (pm.doCsm() && pm.csmAlign()) {
			const coord_t csmRes = std::max(pm.csmAlign()->xres(), pm.csmAlign()->yres());
			coord_t csmBuf = csmRes;
			if (CsmHandler* csm = HandlerRegistrar::get().getHandler<CsmHandler>()) {
				csmBuf = csm->blockBuffer() + csm->fileReach() + csmRes;
			}
			buffer = std::max(buffer, csmBuf);
		}
		return bufferExtent(window.extent, buffer);
	}

	namespace {

		constexpr int kExitOk = 0;
		constexpr int kExitError = 1;
		constexpr int kExitFailures = 2;
		constexpr int kExitStopped = 3;
		constexpr const char* kBlockStage = "lazuli_block";

		std::string currentTimestamp()
		{
			std::time_t now = std::time(nullptr);
			std::tm local{};
#ifdef _WIN32
			localtime_s(&local, &now);
#else
			localtime_r(&now, &local);
#endif
			std::ostringstream ss;
			ss << std::put_time(&local, "%Y-%m-%dT%H:%M:%S");
			return ss.str();
		}

		std::string computerName()
		{
#ifdef _WIN32
			char buf[256]{};
			DWORD size = sizeof(buf);
			if (GetComputerNameA(buf, &size)) {
				return std::string(buf, size);
			}
#endif
			return "unknown";
		}

		uint64_t currentProcessId()
		{
#ifdef _WIN32
			return static_cast<uint64_t>(GetCurrentProcessId());
#else
			return 0;
#endif
		}

		std::string formatNumber(double value)
		{
			if (!std::isfinite(value)) {
				return "0";
			}
			std::ostringstream ss;
			ss << std::setprecision(15) << std::defaultfloat << value;
			return ss.str();
		}

		std::string fnv1aHex(const std::string& text)
		{
			uint64_t hash = 14695981039346656037ULL;
			for (unsigned char ch : text) {
				hash ^= ch;
				hash *= 1099511628211ULL;
			}
			std::ostringstream ss;
			ss << std::hex << std::setfill('0') << std::setw(16) << hash;
			return ss.str();
		}

		std::string csvField(const std::string& field)
		{
			std::string clean;
			clean.reserve(field.size());
			bool needsQuotes = false;
			for (char ch : field) {
				if (ch == '\r' || ch == '\n') {
					clean.push_back(' ');
				}
				else {
					if (ch == ',' || ch == '"') needsQuotes = true;
					clean.push_back(ch);
				}
			}
			if (!needsQuotes) return clean;
			std::string quoted = "\"";
			for (char ch : clean) {
				if (ch == '"') quoted.push_back('"');
				quoted.push_back(ch);
			}
			quoted.push_back('"');
			return quoted;
		}

		std::string formatCsvRow(const std::vector<std::string>& fields)
		{
			std::string line;
			for (size_t i = 0; i < fields.size(); ++i) {
				if (i > 0) line.push_back(',');
				line += csvField(fields[i]);
			}
			line.push_back('\n');
			return line;
		}

		std::string jsonEscape(const std::string& text)
		{
			std::string out;
			out.reserve(text.size() + 8);
			for (unsigned char ch : text) {
				switch (ch) {
				case '"': out += "\\\""; break;
				case '\\': out += "\\\\"; break;
				case '\b': out += "\\b"; break;
				case '\f': out += "\\f"; break;
				case '\n': out += "\\n"; break;
				case '\r': out += "\\r"; break;
				case '\t': out += "\\t"; break;
				default:
					if (ch < 0x20) {
						std::ostringstream ss;
						ss << "\\u" << std::hex << std::setfill('0') << std::setw(4) << (int)ch;
						out += ss.str();
					}
					else {
						out.push_back((char)ch);
					}
				}
			}
			return out;
		}

		bool writeFileAtomic(const fs::path& path, const std::string& content, std::string& error)
		{
			std::error_code ec;
			if (path.has_parent_path()) {
				fs::create_directories(path.parent_path(), ec);
			}
			fs::path tmp = path;
			tmp += ".tmp";
			{
				std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
				if (!out) {
					error = "could not open " + tmp.string() + " for writing";
					return false;
				}
				out.write(content.data(), (std::streamsize)content.size());
				out.flush();
				if (!out.good()) {
					error = "could not write " + tmp.string();
					return false;
				}
			}
#ifdef _WIN32
			if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
				error = "could not replace " + path.string() + " (Windows error " + std::to_string(GetLastError()) + ")";
				return false;
			}
#else
			fs::rename(tmp, path, ec);
			if (ec) {
				error = "could not rename " + tmp.string() + " to " + path.string() + ": " + ec.message();
				return false;
			}
#endif
			return true;
		}

		bool readFileWhole(const fs::path& path, std::string& content)
		{
			std::ifstream in(path, std::ios::binary);
			if (!in) return false;
			std::ostringstream ss;
			ss << in.rdbuf();
			content = ss.str();
			return true;
		}

		// Minimal JSON reader for run_info.json (format_version, engine, settings).
		class JsonReader {
		public:
			explicit JsonReader(const std::string& text) : _text(text) {}

			bool parseRunInfo(int& formatVersion, std::string& engine, std::map<std::string, std::string>& settings)
			{
				skipWs();
				if (!consume('{')) return false;
				bool hasVersion = false;
				bool hasEngine = false;
				while (true) {
					skipWs();
					if (consume('}')) return hasVersion && hasEngine;
					std::string key;
					if (!readString(key)) return false;
					skipWs();
					if (!consume(':')) return false;
					skipWs();
					if (key == "format_version") {
						double num = 0;
						if (!readNumber(num)) return false;
						formatVersion = (int)std::llround(num);
						hasVersion = true;
					}
					else if (key == "engine") {
						if (!readString(engine)) return false;
						hasEngine = true;
					}
					else if (key == "settings") {
						if (!readFlatObject(settings)) return false;
					}
					else {
						if (!skipValue()) return false;
					}
					skipWs();
					if (consume(',')) continue;
					if (consume('}')) return hasVersion && hasEngine;
					return false;
				}
			}

		private:
			const std::string& _text;
			size_t _pos = 0;

			void skipWs()
			{
				while (_pos < _text.size() && (_text[_pos] == ' ' || _text[_pos] == '\t' || _text[_pos] == '\r' || _text[_pos] == '\n')) {
					++_pos;
				}
			}

			bool consume(char expected)
			{
				if (_pos < _text.size() && _text[_pos] == expected) {
					++_pos;
					return true;
				}
				return false;
			}

			bool readString(std::string& out)
			{
				if (!consume('"')) return false;
				out.clear();
				while (_pos < _text.size()) {
					char ch = _text[_pos++];
					if (ch == '"') return true;
					if (ch == '\\') {
						if (_pos >= _text.size()) return false;
						char esc = _text[_pos++];
						switch (esc) {
						case '"': out.push_back('"'); break;
						case '\\': out.push_back('\\'); break;
						case '/': out.push_back('/'); break;
						case 'b': out.push_back('\b'); break;
						case 'f': out.push_back('\f'); break;
						case 'n': out.push_back('\n'); break;
						case 'r': out.push_back('\r'); break;
						case 't': out.push_back('\t'); break;
						case 'u':
							if (_pos + 4 > _text.size()) return false;
							_pos += 4;
							out.push_back('?');
							break;
						default:
							return false;
						}
					}
					else {
						out.push_back(ch);
					}
				}
				return false;
			}

			bool readNumber(double& out)
			{
				size_t start = _pos;
				if (_pos < _text.size() && _text[_pos] == '-') ++_pos;
				while (_pos < _text.size() && std::isdigit((unsigned char)_text[_pos])) ++_pos;
				if (_pos < _text.size() && _text[_pos] == '.') {
					++_pos;
					while (_pos < _text.size() && std::isdigit((unsigned char)_text[_pos])) ++_pos;
				}
				if (_pos < _text.size() && (_text[_pos] == 'e' || _text[_pos] == 'E')) {
					++_pos;
					if (_pos < _text.size() && (_text[_pos] == '+' || _text[_pos] == '-')) ++_pos;
					while (_pos < _text.size() && std::isdigit((unsigned char)_text[_pos])) ++_pos;
				}
				if (_pos == start) return false;
				try {
					out = std::stod(_text.substr(start, _pos - start));
				}
				catch (...) {
					return false;
				}
				return true;
			}

			bool readFlatObject(std::map<std::string, std::string>& out)
			{
				out.clear();
				if (!consume('{')) return false;
				while (true) {
					skipWs();
					if (consume('}')) return true;
					std::string k;
					if (!readString(k)) return false;
					skipWs();
					if (!consume(':')) return false;
					skipWs();
					if (_pos < _text.size() && _text[_pos] == '"') {
						std::string v;
						if (!readString(v)) return false;
						out[k] = v;
					}
					else {
						size_t start = _pos;
						if (!skipValue()) return false;
						out[k] = _text.substr(start, _pos - start);
					}
					skipWs();
					if (consume(',')) continue;
					if (consume('}')) return true;
					return false;
				}
			}

			bool skipValue()
			{
				skipWs();
				if (_pos >= _text.size()) return false;
				char ch = _text[_pos];
				if (ch == '"') {
					std::string ignored;
					return readString(ignored);
				}
				if (ch == '{') {
					++_pos;
					while (true) {
						skipWs();
						if (consume('}')) return true;
						std::string k;
						if (!readString(k)) return false;
						skipWs();
						if (!consume(':')) return false;
						if (!skipValue()) return false;
						skipWs();
						if (consume(',')) continue;
						if (consume('}')) return true;
						return false;
					}
				}
				if (ch == '[') {
					++_pos;
					while (true) {
						skipWs();
						if (consume(']')) return true;
						if (!skipValue()) return false;
						skipWs();
						if (consume(',')) continue;
						if (consume(']')) return true;
						return false;
					}
				}
				if (ch == '-' || std::isdigit((unsigned char)ch)) {
					double ignored = 0;
					return readNumber(ignored);
				}
				if (_text.compare(_pos, 4, "true") == 0) { _pos += 4; return true; }
				if (_text.compare(_pos, 5, "false") == 0) { _pos += 5; return true; }
				if (_text.compare(_pos, 4, "null") == 0) { _pos += 4; return true; }
				return false;
			}
		};

		// Parses complete rows of a CSV text; ignores a trailing line with no
		// newline and returns true if a newline must be appended before adding rows.
		bool parseCsvRows(const std::string& text, std::vector<std::vector<std::string>>& rows)
		{
			rows.clear();
			if (text.empty()) return false;
			size_t pos = 0;
			bool needsNewline = false;
			while (pos < text.size()) {
				std::vector<std::string> fields;
				std::string field;
				bool inQuotes = false;
				bool sawNewline = false;
				while (pos < text.size()) {
					char ch = text[pos++];
					if (inQuotes) {
						if (ch == '"') {
							if (pos < text.size() && text[pos] == '"') {
								field.push_back('"');
								++pos;
							}
							else {
								inQuotes = false;
							}
						}
						else {
							field.push_back(ch);
						}
					}
					else if (ch == '"') {
						inQuotes = true;
					}
					else if (ch == ',') {
						fields.push_back(field);
						field.clear();
					}
					else if (ch == '\r') {
						continue;
					}
					else if (ch == '\n') {
						fields.push_back(field);
						sawNewline = true;
						break;
					}
					else {
						field.push_back(ch);
					}
				}
				if (!sawNewline) {
					needsNewline = true;
					break;
				}
				if (!(fields.size() == 1 && fields[0].empty())) {
					rows.push_back(std::move(fields));
				}
			}
			return needsNewline;
		}

		struct StateRow {
			std::string status;
			std::string outputPath;
			int exitCode = 0;
			std::string settingsKey;
			std::string inputKey;
		};

		struct BlockSpec {
			std::string name;
			GridWindow window;
			Extent readExtent;
			std::string inputKey;
		};

		std::map<std::string, std::string> buildSettingsMap(ParameterManager& pm)
		{
			std::map<std::string, std::string> settings;
			auto collectCategory = [&](ParamCategory cat) {
				std::ostringstream oss;
				pm.writeOptions(oss, cat);
				std::istringstream iss(oss.str());
				std::string line;
				while (std::getline(iss, line)) {
					if (!line.empty() && line.back() == '\r') line.pop_back();
					if (line.empty() || line[0] == '#') continue;
					size_t eq = line.find('=');
					if (eq == std::string::npos) continue;
					std::string key = line.substr(0, eq);
					std::string val = line.substr(eq + 1);
					// Trim surrounding whitespace
					auto trim = [](std::string& s) {
						size_t a = s.find_first_not_of(" \t");
						size_t b = s.find_last_not_of(" \t");
						s = (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
					};
					trim(key);
					trim(val);
					if (key == "output" || key == "block-size" || key == "block-window") continue;
					// Allow multiple entries of the same key (e.g., las=, dem=)
					auto it = settings.find(key);
					if (it == settings.end()) {
						settings[key] = val;
					}
					else {
						it->second += "\n" + val;
					}
				}
			};
			collectCategory(ParamCategory::data);
			collectCategory(ParamCategory::process);
			settings["block_size"] = formatNumber(pm.blockSize());
			return settings;
		}

		std::string computeSettingsKey(const std::map<std::string, std::string>& settings)
		{
			std::string joined;
			for (const auto& [k, v] : settings) {
				joined += k;
				joined.push_back('=');
				joined += v;
				joined.push_back('\n');
			}
			return fnv1aHex(joined);
		}

		std::string formatRunInfo(const std::string& state, const std::string& startedAt,
			const std::vector<std::string>& command, const std::map<std::string, std::string>& settings,
			const Alignment& gridAlign, double blockSizeX, double blockSizeY, const std::string& message)
		{
			std::ostringstream ss;
			ss << "{\n";
			ss << "  \"format_version\": 1,\n";
			ss << "  \"engine\": \"Lazuli\",\n";
			ss << "  \"engine_version\": \"" << jsonEscape(LAZULI_BUILD_ID) << "\",\n";
			ss << "  \"state\": \"" << jsonEscape(state) << "\",\n";
			ss << "  \"process_id\": " << currentProcessId() << ",\n";
			ss << "  \"computer\": \"" << jsonEscape(computerName()) << "\",\n";
			ss << "  \"started_at\": \"" << jsonEscape(startedAt) << "\",\n";
			ss << "  \"updated_at\": \"" << jsonEscape(currentTimestamp()) << "\",\n";
			ss << "  \"message\": \"" << jsonEscape(message) << "\",\n";
			ss << "  \"command\": [";
			for (size_t i = 0; i < command.size(); ++i) {
				if (i > 0) ss << ", ";
				ss << "\"" << jsonEscape(command[i]) << "\"";
			}
			ss << "],\n";
			ss << "  \"stages\": [\"" << kBlockStage << "\"],\n";
			ss << "  \"settings\": {\n";
			size_t si = 0;
			for (const auto& [k, v] : settings) {
				if (si++ > 0) ss << ",\n";
				ss << "    \"" << jsonEscape(k) << "\": \"" << jsonEscape(v) << "\"";
			}
			ss << "\n  },\n";
			ss << "  \"grid\": {\n";
			ss << "    \"min_x\": " << formatNumber(gridAlign.xmin()) << ",\n";
			ss << "    \"min_y\": " << formatNumber(gridAlign.ymin()) << ",\n";
			ss << "    \"max_x\": " << formatNumber(gridAlign.xmax()) << ",\n";
			ss << "    \"max_y\": " << formatNumber(gridAlign.ymax()) << ",\n";
			ss << "    \"tile_size_x\": " << formatNumber(blockSizeX) << ",\n";
			ss << "    \"tile_size_y\": " << formatNumber(blockSizeY) << ",\n";
			ss << "    \"buffer\": 0,\n";
			ss << "    \"fixed_tiles\": true\n";
			ss << "  },\n";
			ss << "  \"crs_wkt\": \"" << jsonEscape(gridAlign.crs().getCompleteWKT()) << "\"\n";
			ss << "}\n";
			return ss.str();
		}

		std::vector<std::string> buildChildBaseArgs(const std::vector<std::string>& originalArgs)
		{
			std::vector<std::string> out;
			for (size_t i = 0; i < originalArgs.size(); ++i) {
				const std::string& arg = originalArgs[i];
				auto matchesOpt = [&](const std::string& opt) {
					return arg == opt || arg.rfind(opt + "=", 0) == 0;
				};
				if (matchesOpt("--block-size") || matchesOpt("--block-window") || matchesOpt("--output")) {
					if (arg.find('=') == std::string::npos && i + 1 < originalArgs.size()) {
						++i;
					}
					continue;
				}
				if (arg == "-O") {
					if (i + 1 < originalArgs.size()) ++i;
					continue;
				}
				if (arg.rfind("-O", 0) == 0 && arg.size() > 2 && arg[1] == 'O') {
					continue;
				}
				out.push_back(arg);
			}
			return out;
		}

#ifdef _WIN32
		std::wstring toWide(const std::string& utf8)
		{
			if (utf8.empty()) return L"";
			int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), nullptr, 0);
			if (len <= 0) return std::wstring(utf8.begin(), utf8.end());
			std::wstring wide(len, L'\0');
			MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), wide.data(), len);
			return wide;
		}

		std::wstring quoteWindowsArg(const std::wstring& arg)
		{
			if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
				return arg;
			}
			std::wstring out = L"\"";
			size_t backslashes = 0;
			for (wchar_t ch : arg) {
				if (ch == L'\\') {
					++backslashes;
				}
				else if (ch == L'"') {
					out.append(backslashes * 2 + 1, L'\\');
					out.push_back(L'"');
					backslashes = 0;
				}
				else {
					out.append(backslashes, L'\\');
					backslashes = 0;
					out.push_back(ch);
				}
			}
			out.append(backslashes * 2, L'\\');
			out.push_back(L'"');
			return out;
		}

		int runChildProcess(const fs::path& exePath, const std::vector<std::string>& args)
		{
			std::wstring cmdLine = quoteWindowsArg(exePath.wstring());
			for (const std::string& arg : args) {
				cmdLine.push_back(L' ');
				cmdLine += quoteWindowsArg(toWide(arg));
			}
			STARTUPINFOW si{};
			si.cb = sizeof(si);
			PROCESS_INFORMATION pi{};
			std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
			cmdBuf.push_back(L'\0');
			if (!CreateProcessW(exePath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
				return -1;
			}
			WaitForSingleObject(pi.hProcess, INFINITE);
			DWORD exitCode = 1;
			GetExitCodeProcess(pi.hProcess, &exitCode);
			CloseHandle(pi.hThread);
			CloseHandle(pi.hProcess);
			return static_cast<int>(exitCode);
		}
#endif

		bool directoryHasTif(const fs::path& dir)
		{
			std::error_code ec;
			if (!fs::exists(dir, ec)) return false;
			for (const auto& entry : fs::recursive_directory_iterator(dir, ec)) {
				if (entry.is_regular_file() && entry.path().extension() == ".tif") {
					return true;
				}
			}
			return false;
		}

		bool buildBlockVrts(const fs::path& outDir, const std::vector<fs::path>& doneBlockDirs, std::string& error)
		{
			// Group raster files by relative path across all done blocks
			std::map<fs::path, std::vector<fs::path>> byRelPath;
			for (const fs::path& blockDir : doneBlockDirs) {
				std::error_code ec;
				if (!fs::exists(blockDir, ec)) continue;
				for (const auto& entry : fs::recursive_directory_iterator(blockDir, ec)) {
					if (!entry.is_regular_file()) continue;
					if (entry.path().extension() != ".tif") continue;
					fs::path rel = fs::relative(entry.path(), blockDir, ec);
					if (ec) continue;
					bool skip = false;
					for (const auto& part : rel) {
						const std::string name = part.string();
						if (name == "Temp" || name == "RunParameters") {
							skip = true;
							break;
						}
					}
					if (skip) continue;
					byRelPath[rel].push_back(entry.path());
				}
			}

			for (const auto& [rel, inputs] : byRelPath) {
				if (inputs.empty()) continue;
				fs::path vrtPath = outDir / rel;
				vrtPath.replace_extension(".vrt");
				std::error_code ec;
				fs::create_directories(vrtPath.parent_path(), ec);
				fs::path tmpPath = vrtPath;
				tmpPath += ".tmp";

				std::vector<std::string> inputStrings;
				inputStrings.reserve(inputs.size());
				std::vector<const char*> cStrings;
				cStrings.reserve(inputs.size());
				for (const fs::path& p : inputs) {
					inputStrings.push_back(p.string());
					cStrings.push_back(inputStrings.back().c_str());
				}
				GDALDatasetH vrt = GDALBuildVRT(tmpPath.string().c_str(), (int)cStrings.size(), nullptr, cStrings.data(), nullptr, nullptr);
				if (!vrt) {
					error = "GDALBuildVRT failed for " + vrtPath.string();
					return false;
				}
				GDALClose(vrt);
#ifdef _WIN32
				if (!MoveFileExW(tmpPath.c_str(), vrtPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
					error = "could not replace " + vrtPath.string();
					return false;
				}
#else
				fs::rename(tmpPath, vrtPath, ec);
				if (ec) {
					error = "could not rename " + tmpPath.string() + " to " + vrtPath.string();
					return false;
				}
#endif
			}
			return true;
		}

		class AppendCsv {
		public:
			bool open(const fs::path& path, const std::vector<std::string>& header, bool writeHeader, bool addLeadingNewline)
			{
				std::error_code ec;
				if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
				_out.open(path, std::ios::binary | std::ios::app);
				if (!_out) return false;
				if (writeHeader) {
					std::string h = formatCsvRow(header);
					_out.write(h.data(), (std::streamsize)h.size());
				}
				else if (addLeadingNewline) {
					_out.put('\n');
				}
				_out.flush();
				return _out.good();
			}

			bool append(const std::vector<std::string>& fields)
			{
				if (!_out.is_open()) return false;
				std::string line = formatCsvRow(fields);
				_out.write(line.data(), (std::streamsize)line.size());
				_out.flush();
				return _out.good();
			}

		private:
			std::ofstream _out;
		};

	} // namespace

	int runInBlocks(const std::vector<std::string>& originalArgs)
	{
		LazuliLogger& log = LazuliLogger::getLogger();
		ParameterManager& pm = parameterManager();

		// 1. Refuse products that do not support block windowing yet
		std::vector<std::string> unsupported;
		if (pm.doTaos()) unsupported.push_back("tree detection / crown segmentation (TAO)");
		if (pm.doQaReport()) unsupported.push_back("QA report");
		if (pm.doFlightlineVector()) unsupported.push_back("flightlines");
		if (pm.doIntensityMetrics() || pm.doSpectralMetrics()) unsupported.push_back("band/spectral metrics");
		if (!unsupported.empty()) {
			std::string list;
			for (size_t i = 0; i < unsupported.size(); ++i) {
				if (i > 0) list += ", ";
				list += unsupported[i];
			}
			std::string msg = "Block runs (--block-size) do not support: " + list +
				". Turn those products off or run without --block-size.";
			log.logError(msg);
			lazuliCerr << msg << "\n";
			return kExitError;
		}

		// 2. Prepare project metadata (full metric grid, LAS/DEM extents, CRS)
		if (!pm.prepareForRun()) {
			std::string msg = "Block run could not prepare project inputs.";
			log.logError(msg);
			lazuliCerr << msg << "\n";
			return kExitError;
		}

		const fs::path outDir = fs::absolute(pm.outFolder()).lexically_normal();
		const fs::path processingDir = outDir / "_processing";
		const fs::path blocksRoot = processingDir / "blocks";
		const fs::path runInfoPath = processingDir / "run_info.json";
		const fs::path tilesPath = processingDir / "tiles.csv";
		const fs::path statePath = processingDir / "pipeline_state.csv";
		const fs::path inputFilesPath = processingDir / "input_files.csv";
		const fs::path stopRequestPath = processingDir / "stop.request";

		// 3. Build settings map and verify any existing run folder matches
		std::map<std::string, std::string> settings = buildSettingsMap(pm);
		const std::string settingsKey = computeSettingsKey(settings);
		const std::string startedAt = currentTimestamp();

		if (fs::exists(runInfoPath)) {
			std::string jsonText;
			if (!readFileWhole(runInfoPath, jsonText)) {
				lazuliCerr << "Error: could not read " << runInfoPath.string() << ". Folder left unchanged.\n";
				pm.cleanAfterRun();
				return kExitError;
			}
			int version = 0;
			std::string engine;
			std::map<std::string, std::string> oldSettings;
			JsonReader reader(jsonText);
			if (!reader.parseRunInfo(version, engine, oldSettings) || version != 1 || engine != "Lazuli") {
				lazuliCerr << "Error: " << runInfoPath.string() << " is not a Lazuli format_version 1 run folder. Folder left unchanged.\n";
				pm.cleanAfterRun();
				return kExitError;
			}
			for (const auto& [k, v] : settings) {
				auto it = oldSettings.find(k);
				if (it == oldSettings.end()) {
					lazuliCerr << "Error: setting '" << k << "' changed (was missing, now '" << v << "'). Use a new output folder.\n";
					pm.cleanAfterRun();
					return kExitError;
				}
				if (it->second != v) {
					lazuliCerr << "Error: setting '" << k << "' changed (was '" << it->second << "', now '" << v << "'). Use a new output folder.\n";
					pm.cleanAfterRun();
					return kExitError;
				}
			}
			for (const auto& [k, v] : oldSettings) {
				if (settings.find(k) == settings.end()) {
					lazuliCerr << "Error: setting '" << k << "' changed (was '" << v << "', now missing). Use a new output folder.\n";
					pm.cleanAfterRun();
					return kExitError;
				}
			}
		}

		// 4. Plan blocks on the full metric grid
		const Alignment fullAlign = *pm.metricAlign();
		coord_t blockWidthCrs = pm.blockSize();
		if (auto unit = fullAlign.crs().getXYLinearUnits()) {
			blockWidthCrs = pm.outUnits().convertOneFromThis(pm.blockSize(), *unit);
		}
		const rowcol_t blockCols = std::max<rowcol_t>(1, (rowcol_t)std::llround(blockWidthCrs / fullAlign.xres()));
		const rowcol_t blockRows = std::max<rowcol_t>(1, (rowcol_t)std::llround(blockWidthCrs / fullAlign.yres()));
		const double blockSizeX = blockCols * fullAlign.xres();
		const double blockSizeY = blockRows * fullAlign.yres();

		// Describe input files for input_keys and input_files.csv
		LasFileParameter& lasParam = pm.getParam<LasFileParameter>();
		const auto& lasNames = lasParam.lasFileNames();
		const auto& lasExts = pm.lasExtents();
		const auto& rejected = lasParam.rejectedFiles();

		struct FileIdentity {
			std::string path;
			std::string idText;
			Extent extent;
		};
		std::vector<FileIdentity> fileIds;
		fileIds.reserve(lasNames.size());
		for (size_t i = 0; i < lasNames.size(); ++i) {
			std::error_code ec;
			fs::path absPath = fs::absolute(lasNames[i], ec).lexically_normal();
			uintmax_t sz = fs::file_size(absPath, ec);
			auto mt = fs::last_write_time(absPath, ec);
			long long mtVal = ec ? 0 : (long long)mt.time_since_epoch().count();
			fileIds.push_back({ absPath.string(), absPath.string() + "|" + std::to_string(sz) + "|" + std::to_string(mtVal) + "\n", lasExts[i] });
		}

		std::vector<BlockSpec> blocks;
		for (rowcol_t r = 0, bi = 0; r < fullAlign.nrow(); r += blockRows, ++bi) {
			for (rowcol_t c = 0, bj = 0; c < fullAlign.ncol(); c += blockCols, ++bj) {
				BlockSpec spec;
				std::ostringstream nm;
				nm << "block_r" << std::setw(3) << std::setfill('0') << bi << "_c" << std::setw(3) << std::setfill('0') << bj;
				spec.name = nm.str();
				spec.window = GridWindow::part(fullAlign, r, c, blockRows, blockCols);
				spec.readExtent = blockReadExtentForWindow(pm, spec.window);

				std::vector<std::string> ids;
				for (const auto& fid : fileIds) {
					if (fid.extent.overlapsUnsafe(spec.readExtent)) {
						ids.push_back(fid.idText);
					}
				}
				if (!ids.empty()) {
					std::sort(ids.begin(), ids.end());
					std::string joined;
					for (const auto& s : ids) joined += s;
					spec.inputKey = fnv1aHex(joined);
				}
				blocks.push_back(std::move(spec));
			}
		}

		// 5. Read existing pipeline_state.csv (ignoring a cut-off last row)
		std::unordered_map<std::string, StateRow> latestState;
		bool stateHasHeader = false;
		bool stateNeedsNewline = false;
		if (fs::exists(statePath)) {
			std::string stateText;
			readFileWhole(statePath, stateText);
			std::vector<std::vector<std::string>> rows;
			stateNeedsNewline = parseCsvRows(stateText, rows);
			if (!rows.empty()) {
				const auto& header = rows[0];
				auto colIdx = [&](const std::string& name) -> int {
					for (size_t i = 0; i < header.size(); ++i) {
						if (header[i] == name) return (int)i;
					}
					return -1;
				};
				int cTile = colIdx("tile");
				int cStage = colIdx("stage");
				int cStatus = colIdx("status");
				int cOut = colIdx("output_path");
				int cExit = colIdx("exit_code");
				int cSKey = colIdx("settings_key");
				int cIKey = colIdx("input_key");
				if (cTile < 0 || cStage < 0 || cStatus < 0 || cOut < 0 || cExit < 0 || cSKey < 0 || cIKey < 0) {
					lazuliCerr << "Error: " << statePath.string() << " does not have the expected columns. Folder left unchanged.\n";
					pm.cleanAfterRun();
					return kExitError;
				}
				stateHasHeader = true;
				for (size_t ri = 1; ri < rows.size(); ++ri) {
					const auto& row = rows[ri];
					if (row.size() < header.size()) continue; // ignore short/cut-off row
					StateRow sr;
					sr.status = row[cStatus];
					sr.outputPath = row[cOut];
					sr.exitCode = std::atoi(row[cExit].c_str());
					sr.settingsKey = row[cSKey];
					sr.inputKey = row[cIKey];
					latestState[row[cTile] + "\n" + row[cStage]] = std::move(sr);
				}
			}
		}

		// 6. Initialize processing folder files (remove stale stop.request)
		std::error_code ec;
		fs::create_directories(blocksRoot, ec);
		fs::remove(stopRequestPath, ec);

		std::string error;
		{
			std::string tilesCsv = formatCsvRow({ "tile", "min_x", "min_y", "max_x", "max_y" });
			for (const auto& b : blocks) {
				tilesCsv += formatCsvRow({ b.name, formatNumber(b.window.extent.xmin()), formatNumber(b.window.extent.ymin()),
					formatNumber(b.window.extent.xmax()), formatNumber(b.window.extent.ymax()) });
			}
			if (!writeFileAtomic(tilesPath, tilesCsv, error)) {
				lazuliCerr << "Error: " << error << "\n";
				pm.cleanAfterRun();
				return kExitError;
			}
		}

		if (!writeFileAtomic(runInfoPath, formatRunInfo("running", startedAt, originalArgs, settings, fullAlign, blockSizeX, blockSizeY, "Running blocks"), error)) {
			lazuliCerr << "Error: " << error << "\n";
			pm.cleanAfterRun();
			return kExitError;
		}

		bool hadInputProblems = !rejected.empty();
		{
			bool inputExists = fs::exists(inputFilesPath);
			AppendCsv inputCsv;
			if (inputCsv.open(inputFilesPath, { "path", "status", "points_expected", "points_read", "min_x", "min_y", "max_x", "max_y", "message" }, !inputExists, false)) {
				for (const auto& fid : fileIds) {
					inputCsv.append({ fid.path, "ok", "", "",
						formatNumber(fid.extent.xmin()), formatNumber(fid.extent.ymin()),
						formatNumber(fid.extent.xmax()), formatNumber(fid.extent.ymax()), "" });
				}
				for (const auto& rej : rejected) {
					inputCsv.append({ rej.path, rej.isHeaderRead ? "damaged" : "unreadable",
						rej.isHeaderRead ? std::to_string(rej.pointsExpected) : "", "",
						rej.isHeaderRead ? formatNumber(rej.extent.xmin()) : "",
						rej.isHeaderRead ? formatNumber(rej.extent.ymin()) : "",
						rej.isHeaderRead ? formatNumber(rej.extent.xmax()) : "",
						rej.isHeaderRead ? formatNumber(rej.extent.ymax()) : "",
						rej.reason });
				}
			}
		}

		AppendCsv stateCsv;
		if (!stateCsv.open(statePath,
			{ "tile", "stage", "status", "output_path", "exit_code", "started_at", "finished_at", "settings_key", "input_key", "message" },
			!stateHasHeader, stateNeedsNewline)) {
			lazuliCerr << "Error: could not open " << statePath.string() << " for writing.\n";
			pm.cleanAfterRun();
			return kExitError;
		}

		// Free coordinator resources before running child processes
		pm.cleanAfterRun();

		// 7. Run each unfinished block in its own process
		const std::vector<std::string> baseArgs = buildChildBaseArgs(originalArgs);
		const fs::path exePath = executableFilePath();
		bool hadFailures = hadInputProblems;
		std::vector<fs::path> doneBlockDirs;

		for (size_t i = 0; i < blocks.size(); ++i) {
			const BlockSpec& b = blocks[i];
			if (fs::exists(stopRequestPath, ec)) {
				fs::remove(stopRequestPath, ec);
				writeFileAtomic(runInfoPath, formatRunInfo("stopped", startedAt, originalArgs, settings, fullAlign, blockSizeX, blockSizeY, "Stopped on request"), error);
				lazuliCout << "Block run stopped on request after " << i << " of " << blocks.size() << " block(s).\n";
				return kExitStopped;
			}

			const std::string stateKey = b.name + "\n" + kBlockStage;
			auto prev = latestState.find(stateKey);

			if (b.inputKey.empty()) {
				if (prev == latestState.end() || prev->second.status != "no_data" || prev->second.settingsKey != settingsKey || prev->second.inputKey != b.inputKey) {
					const std::string ts = currentTimestamp();
					stateCsv.append({ b.name, kBlockStage, "no_data", "", "0", ts, ts, settingsKey, "", "no input file covers the block" });
				}
				continue;
			}

			const fs::path blockOutDir = blocksRoot / b.name;
			if (prev != latestState.end() && prev->second.status == "done" &&
				prev->second.settingsKey == settingsKey && prev->second.inputKey == b.inputKey &&
				directoryHasTif(blockOutDir)) {
				if (prev->second.exitCode == 2) hadFailures = true;
				doneBlockDirs.push_back(blockOutDir);
				continue;
			}

			const std::string blockStarted = currentTimestamp();
			stateCsv.append({ b.name, kBlockStage, "running", blockOutDir.string(), "0", blockStarted, "", settingsKey, b.inputKey, "" });

			std::vector<std::string> childArgs = baseArgs;
			childArgs.push_back("--output=" + blockOutDir.string());
			std::ostringstream winArg;
			winArg << b.window.firstRow << "," << b.window.firstCol << "," << b.window.align.nrow() << "," << b.window.align.ncol();
			childArgs.push_back("--block-window=" + winArg.str());

			lazuliCout << "[Block " << (i + 1) << "/" << blocks.size() << "] " << b.name << " (" << winArg.str() << ")...\n";
			const int childExit = runChildProcess(exePath, childArgs);
			const std::string blockFinished = currentTimestamp();

			if (childExit == 0) {
				stateCsv.append({ b.name, kBlockStage, "done", blockOutDir.string(), "0", blockStarted, blockFinished, settingsKey, b.inputKey, "" });
				doneBlockDirs.push_back(blockOutDir);
			}
			else if (childExit == 2) {
				hadFailures = true;
				stateCsv.append({ b.name, kBlockStage, "done", blockOutDir.string(), "2", blockStarted, blockFinished, settingsKey, b.inputKey, "block finished with damaged or unreadable input" });
				doneBlockDirs.push_back(blockOutDir);
			}
			else {
				hadFailures = true;
				stateCsv.append({ b.name, kBlockStage, "failed", blockOutDir.string(), std::to_string(childExit), blockStarted, blockFinished, settingsKey, b.inputKey, "block process exited with code " + std::to_string(childExit) });
			}
		}

		// 8. Build VRT mosaics over completed blocks
		if (!doneBlockDirs.empty() && !buildBlockVrts(outDir, doneBlockDirs, error)) {
			lazuliCerr << "Error building VRTs: " << error << "\n";
			writeFileAtomic(runInfoPath, formatRunInfo("finished_with_failures", startedAt, originalArgs, settings, fullAlign, blockSizeX, blockSizeY, "VRT build failed: " + error), error);
			return kExitError;
		}

		const std::string finalState = hadFailures ? "finished_with_failures" : "finished";
		const std::string finalMsg = hadFailures ? "Block run finished with failures or damaged input." : "Block run finished.";
		writeFileAtomic(runInfoPath, formatRunInfo(finalState, startedAt, originalArgs, settings, fullAlign, blockSizeX, blockSizeY, finalMsg), error);
		lazuliCout << finalMsg << " (" << doneBlockDirs.size() << " block(s) with output)\n";
		return hadFailures ? kExitFailures : kExitOk;
	}

} // namespace lazuli
