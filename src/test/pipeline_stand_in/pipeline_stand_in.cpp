// A small program that behaves like FUSION2's pipeline.exe as seen from outside: it takes the same
// command line, writes the files in docs/run_folder_format.md, resumes, obeys stop.request, and uses the
// same exit codes. It does no processing. Tests and screenshots of the FUSION2 Pipeline tab use it.
//
// What it pretends is set by stand_in.txt in the input folder, one name=value per line:
//   columns, rows     number of tiles
//   stage_ms          time taken by each stage of a tile
//   fail, no_data     names of tiles, with commas between
//   damaged           name of an input file to report as damaged
//   crash_after       end abruptly after this many tiles, leaving a line cut short
//   child             1 to start a second process that only waits, as a stage's program would

#include<algorithm>
#include<atomic>
#include<ctime>
#include<filesystem>
#include<fstream>
#include<iostream>
#include<map>
#include<mutex>
#include<set>
#include<sstream>
#include<string>
#include<thread>
#include<vector>

#define NOMINMAX
#include<windows.h>

namespace fs = std::filesystem;

static std::string utf8(const std::wstring& w) {
	int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string s(n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
	return s;
}

static std::wstring wide(const std::string& s) {
	int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
	std::wstring w(n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
	return w;
}

static std::string nowText() {
	std::time_t t = std::time(nullptr);
	std::tm tm{};
	localtime_s(&tm, &t);
	char buffer[32];
	std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S", &tm);
	return buffer;
}

static std::vector<std::string> split(const std::string& s) {
	std::vector<std::string> out;
	std::stringstream ss(s);
	std::string item;
	while (std::getline(ss, item, ',')) {
		out.push_back(item);
	}
	return out;
}

static std::string json(const std::string& s) {
	std::string out = "\"";
	for (char c : s) {
		if (c == '"' || c == '\\') {
			out += '\\';
		}
		out += c;
	}
	return out + "\"";
}

int wmain(int argc, wchar_t* argv[])
{
	//1. command line
	std::vector<std::string> args;
	std::map<std::string, std::string> options;
	for (int i = 1; i < argc; ++i) {
		args.push_back(utf8(argv[i]));
		size_t colon = args.back().find(':');
		std::string name = args.back().substr(1, colon == std::string::npos ? colon : colon - 1);
		options[name] = colon == std::string::npos ? "true" : args.back().substr(colon + 1);
	}
	if (options.count("wait")) {
		Sleep(std::stoi(options["wait"]));
		return 0;
	}
	if (!options.count("input") || !options.count("output") || !options.count("pipeline")) {
		std::cerr << "Error: /input, /output and /pipeline are required.\n";
		return 1;
	}
	fs::path input = wide(options["input"]);
	fs::path output = wide(options["output"]);
	if (!fs::exists(input)) {
		std::cerr << "Error: the input " << options["input"] << " does not exist.\n";
		return 1;
	}
	std::vector<std::string> stages = split(options["pipeline"]);

	//2. what to pretend
	std::map<std::string, std::string> pretend = { {"columns", "4"}, {"rows", "3"}, {"stage_ms", "5"}, {"crash_after", "0"} };
	{
		std::ifstream file(input / "stand_in.txt");
		std::string line;
		while (std::getline(file, line)) {
			size_t equals = line.find('=');
			if (equals != std::string::npos) {
				pretend[line.substr(0, equals)] = line.substr(equals + 1);
			}
		}
	}
	const int columns = std::stoi(pretend["columns"]), rows = std::stoi(pretend["rows"]);
	const int stageMs = std::stoi(pretend["stage_ms"]), crashAfter = std::stoi(pretend["crash_after"]);
	std::vector<std::string> failList = split(pretend["fail"]), emptyList = split(pretend["no_data"]);
	std::set<std::string> fail(failList.begin(), failList.end()), empty(emptyList.begin(), emptyList.end());

	fs::path folder = options.count("processingdir") ? fs::path(wide(options["processingdir"])) : output / "_processing";
	fs::create_directories(folder);
	{
		std::ofstream file(folder / "arguments.txt", std::ios::binary);
		for (const std::string& a : args) {
			file << a << "\n";
		}
	}

	//3. run_info.json and tiles.csv
	const std::string startedAt = nowText();
	auto replaceFile = [&](const fs::path& name, const std::string& text) {
		fs::path temporary = folder / (name.wstring() + L".tmp");
		std::ofstream(temporary, std::ios::binary) << text;
		for (int i = 0; i < 50 && !MoveFileExW(temporary.c_str(), (folder / name).c_str(), MOVEFILE_REPLACE_EXISTING); ++i) {
			Sleep(20);
		}
	};
	auto writeInfo = [&](const std::string& state) {
		wchar_t computer[256];
		DWORD size = 256;
		GetComputerNameW(computer, &size);
		std::ostringstream out;
		out << "{\n  \"format_version\": 1,\n  \"engine\": \"FUSION2\",\n  \"engine_version\": \"stand-in\",\n  \"state\": \"" << state
			<< "\",\n  \"process_id\": " << GetCurrentProcessId() << ",\n  \"computer\": " << json(utf8(std::wstring(computer, size)))
			<< ",\n  \"started_at\": \"" << startedAt << "\",\n  \"updated_at\": \"" << nowText() << "\",\n  \"command\": [";
		for (size_t i = 0; i < args.size(); ++i) {
			out << (i ? ", " : "") << json(args[i]);
		}
		out << "],\n  \"stages\": [";
		for (size_t i = 0; i < stages.size(); ++i) {
			out << (i ? ", " : "") << json(stages[i]);
		}
		out << "],\n  \"settings\": {\"buffer\": " << json(options["buffer"]) << "},\n  \"grid\": {\"min_x\": 500000, \"min_y\": 4400000, \"max_x\": "
			<< 500000 + columns * 1000 << ", \"max_y\": " << 4400000 + rows * 1000
			<< ", \"tile_size_x\": 1000, \"tile_size_y\": 1000, \"buffer\": 50, \"fixed_tiles\": false},\n  \"crs_wkt\": \"\"\n}\n";
		replaceFile("run_info.json", out.str());
	};
	std::vector<std::string> tiles;
	{
		std::ostringstream out;
		out << "tile,min_x,min_y,max_x,max_y\n";
		for (int i = 0; i < rows * columns; ++i) {
			char name[16];
			snprintf(name, sizeof(name), "tile_%04d", i + 1);
			tiles.push_back(name);
			int x = 500000 + (i % columns) * 1000, y = 4400000 + (rows - 1 - i / columns) * 1000;
			out << name << "," << x << "," << y << "," << x + 1000 << "," << y + 1000 << "\n";
		}
		replaceFile("tiles.csv", out.str());
	}
	if (options.count("plan")) {
		writeInfo("planned");
		return 0;
	}
	fs::remove(folder / "stop.request");
	writeInfo("running");

	//4. what is finished already
	fs::path statePath = folder / "pipeline_state.csv";
	std::map<std::string, std::string> last;
	bool hasState = false, endsWithBreak = true;
	if (!options.count("rebuild")) {
		std::ifstream file(statePath, std::ios::binary);
		std::stringstream all;
		all << file.rdbuf();
		std::string text = all.str(), line;
		hasState = text.size() > 0;
		endsWithBreak = text.empty() || text.back() == '\n';
		while (std::getline(all, line)) {
			std::vector<std::string> f = split(line);
			if (f.size() >= 3) {
				last[f[0] + "|" + f[1]] = f[2];
			}
		}
	}
	std::ofstream state(statePath, std::ios::binary | (hasState ? std::ios::app : std::ios::trunc));
	if (!hasState) {
		state << "tile,stage,status,output_path,exit_code,started_at,finished_at,settings_key,input_key,message\n" << std::flush;
	}
	else if (!endsWithBreak) {
		state << "\n" << std::flush;
	}

	//5. input files
	bool anyDamaged = pretend["damaged"].size() > 0;
	{
		std::ofstream file(folder / "input_files.csv", std::ios::binary);
		file << "path,status,points_expected,points_read,min_x,min_y,max_x,max_y,message\n";
		file << "\"C:\\points, north\\good.laz\",ok,1000,1000,500000,4400000,501000,4401000,\n";
		if (anyDamaged) {
			file << pretend["damaged"] << ",damaged,1000,412,501000,4400000,502000,4401000,\"Only 412 of 1000 points could be read\"\n";
		}
	}
	if (pretend["child"] == "1") {
		STARTUPINFOW startup{ sizeof(startup) };
		PROCESS_INFORMATION info{};
		std::wstring line = L"\"" + std::wstring(argv[0]) + L"\" /wait:60000";
		CreateProcessW(argv[0], line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info);
		std::ofstream(folder / "child.pid") << info.dwProcessId;
	}

	//6. tiles
	std::mutex mutex;
	std::atomic<size_t> nextTile = 0;
	std::atomic<int> finished = 0;
	std::atomic<bool> stopped = false;
	auto record = [&](const std::string& tile, const std::string& stage, const std::string& status, int code,
		const std::string& start, const std::string& message) {
		std::lock_guard<std::mutex> lock{ mutex };
		last[tile + "|" + stage] = status;
		state << tile << "," << stage << "," << status << ",\"" << utf8((folder / tile / (stage + ".tif")).wstring()) << "\"," << code << ","
			<< start << "," << (status == "running" ? "" : nowText()) << ",s1,i1," << message << "\n" << std::flush;
	};
	auto work = [&]() {
		while (!stopped) {
			size_t i = nextTile++;
			if (i >= tiles.size()) {
				return;
			}
			const std::string& tile = tiles[i];
			bool hadFailure = false;
			{
				std::lock_guard<std::mutex> lock{ mutex };
				for (const std::string& stage : stages) {
					hadFailure = hadFailure || last[tile + "|" + stage] == "failed";
				}
			}
			if (options.count("retryfailed") && !hadFailure) {
				continue;
			}
			if (fs::exists(folder / "stop.request")) {
				stopped = true;
				return;
			}
			bool worked = false;
			for (size_t s = 0; s < stages.size(); ++s) {
				std::string before;
				{
					std::lock_guard<std::mutex> lock{ mutex };
					before = last[tile + "|" + stages[s]];
				}
				if (before == "no_data") {
					break;
				}
				if (before == "done") {
					continue;
				}
				worked = true;
				std::string start = nowText();
				record(tile, stages[s], "running", 0, start, "");
				Sleep(stageMs);
				if (s == 0 && empty.count(tile)) {
					record(tile, stages[s], "no_data", 0, start, "No input file covers this tile");
					break;
				}
				//a tile fails the first time only when the run is not a retry
				if (s + 1 == stages.size() && fail.count(tile) && !options.count("retryfailed")) {
					fs::create_directories(folder / tile);
					std::ofstream(folder / tile / "log.txt") << "pretend failure\n";
					record(tile, stages[s], "failed", 1, start, "\"The program ended with code 1, \"\"out of memory\"\"\"");
					break;
				}
				record(tile, stages[s], "done", 0, start, "");
			}
			if (worked && ++finished == crashAfter) {
				std::lock_guard<std::mutex> lock{ mutex };
				state << tile << "," << stages[0] << ",do" << std::flush;
				TerminateProcess(GetCurrentProcess(), 0xC0000005);
			}
		}
	};
	std::vector<std::thread> threads;
	int nThread = options.count("threads") ? std::stoi(options["threads"]) : 1;
	for (int i = 0; i < nThread; ++i) {
		threads.emplace_back(work);
	}
	for (std::thread& t : threads) {
		t.join();
	}

	//7. result
	if (stopped) {
		fs::remove(folder / "stop.request");
		writeInfo("stopped");
		return 3;
	}
	bool anyFailed = std::any_of(last.begin(), last.end(), [](const auto& entry) { return entry.second == "failed"; });
	writeInfo(anyFailed || anyDamaged ? "finished_with_failures" : "finished");
	std::cout << "Pretend run finished\n";
	return anyFailed || anyDamaged ? 2 : 0;
}
