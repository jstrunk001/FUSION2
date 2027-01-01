#include"PipelineProcess.hpp"
#include"PipelineCommand.hpp"
#include"RunFolder.hpp"

#include<algorithm>
#include<cstdio>
#include<fstream>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include<windows.h>

namespace lazuli {

	namespace {
		std::string windowsError(DWORD code) {
			wchar_t* text = nullptr;
			DWORD size = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
				nullptr, code, 0, (wchar_t*)&text, 0, nullptr);
			std::wstring message(text ? text : L"", size);
			LocalFree(text);
			while (message.size() && (message.back() == L'\n' || message.back() == L'\r')) {
				message.pop_back();
			}
			return message.empty() ? "Windows error " + std::to_string(code) : pathToUtf8(std::filesystem::path(message));
		}

		//closes a handle at the end of a scope
		struct Handle {
			HANDLE value = nullptr;
			~Handle() {
				if (value && value != INVALID_HANDLE_VALUE) {
					CloseHandle(value);
				}
			}
			bool valid() const { return value && value != INVALID_HANDLE_VALUE; }
		};

		struct Started {
			HANDLE process = nullptr;
			HANDLE job = nullptr;
			DWORD id = 0;
		};

		//starts a program with no window, its output going to output and nothing on its input
		bool startHidden(const std::filesystem::path& program, const std::vector<std::string>& arguments,
			HANDLE output, Started& started, std::string& error)
		{
			SECURITY_ATTRIBUTES inheritable{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
			Handle input{ CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable, OPEN_EXISTING, 0, nullptr) };

			//only these two handles go to the new program. Passing on every inheritable handle of Lazuli would
			//keep files open for as long as the run lasts.
			HANDLE inherited[2] = { output, input.value };
			SIZE_T attributeSize = 0;
			InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
			std::vector<char> attributeMemory(attributeSize);
			auto attributes = (LPPROC_THREAD_ATTRIBUTE_LIST)attributeMemory.data();
			if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeSize)) {
				error = windowsError(GetLastError());
				return false;
			}
			UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr);

			STARTUPINFOEXW startup{};
			startup.StartupInfo.cb = sizeof(startup);
			startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
			startup.StartupInfo.hStdInput = input.value;
			startup.StartupInfo.hStdOutput = output;
			startup.StartupInfo.hStdError = output;
			startup.lpAttributeList = attributes;

			std::wstring commandLine = pathFromUtf8(windowsCommandLine(pathToUtf8(program), arguments)).native();
			std::wstring folder = program.parent_path().native();
			PROCESS_INFORMATION info{};
			//The job groups the program with everything it starts, so that a forced stop reaches exactly those.
			//It has no "end when closed" limit, so the run outlives Lazuli.
			//Breaking away keeps the run going when Lazuli itself was started inside a job that ends its members.
			const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
			BOOL made = FALSE;
			for (DWORD extra : { (DWORD)CREATE_BREAKAWAY_FROM_JOB, (DWORD)0 }) {
				std::wstring editable = commandLine; //CreateProcess may write to it
				made = CreateProcessW(program.c_str(), editable.data(), nullptr, nullptr, TRUE, flags | extra, nullptr,
					folder.empty() ? nullptr : folder.c_str(), &startup.StartupInfo, &info);
				if (made || GetLastError() != ERROR_ACCESS_DENIED) {
					break;
				}
			}
			DWORD code = GetLastError();
			DeleteProcThreadAttributeList(attributes);
			if (!made) {
				error = windowsError(code);
				return false;
			}
			started.process = info.hProcess;
			started.id = info.dwProcessId;
			started.job = CreateJobObjectW(nullptr, nullptr);
			if (started.job && !AssignProcessToJobObject(started.job, info.hProcess)) {
				CloseHandle(started.job);
				started.job = nullptr;
			}
			ResumeThread(info.hThread);
			CloseHandle(info.hThread);
			return true;
		}

		bool isFile(const std::filesystem::path& path) {
			std::error_code ec;
			return std::filesystem::is_regular_file(path, ec);
		}
	}

	std::filesystem::path thisProgramFolder()
	{
		std::vector<wchar_t> buffer(32768);
		DWORD size = GetModuleFileNameW(nullptr, buffer.data(), (DWORD)buffer.size());
		return std::filesystem::path(std::wstring(buffer.data(), size)).parent_path();
	}

	PipelineProgram findPipelineProgram(const std::filesystem::path& folder)
	{
		PipelineProgram out;
		out.path = folder / "pipeline.exe";
		out.found = !folder.empty() && isFile(out.path);
		return out;
	}

	PipelineLaunch pipelineLaunch(const PipelineTools& tools, const PipelineSettings& settings, PipelineAction action)
	{
		PipelineLaunch out{ tools.program.path, tools.program.leadingArguments };
		std::vector<std::string> options = pipelineArguments(settings, action);
		out.arguments.insert(out.arguments.end(), options.begin(), options.end());
		return out;
	}

	std::filesystem::path findPipelineToolsFolder(const std::filesystem::path& programFolder, const std::filesystem::path& remembered)
	{
		for (const std::filesystem::path& folder : { programFolder, remembered }) {
			if (findPipelineProgram(folder).found) {
				return folder;
			}
		}
		return {};
	}

	PipelineTools inspectPipelineTools(const std::filesystem::path& folder)
	{
		PipelineTools out;
		out.folder = folder;
		out.program = findPipelineProgram(folder);
		out.found = out.program.found;
		if (!out.found) {
			return out;
		}

		//1. version, from the first line of build_info.txt: "FUSION2 tools v0.0.8-20261225-234533"
		std::ifstream buildInfo(folder / "build_info.txt");
		std::string line;
		if (std::getline(buildInfo, line)) {
			size_t v = line.find(" v");
			if (v != std::string::npos) {
				out.version = line.substr(v + 2);
				while (out.version.size() && (out.version.back() == '\r' || out.version.back() == ' ')) {
					out.version.pop_back();
				}
			}
		}

		//2. the programs the stages run
		for (const PipelineStageSpec& stage : pipelineStages()) {
			if (!isFile(folder / (stage.name + ".exe"))) {
				out.missing.push_back(stage.name);
			}
		}
		return out;
	}

	std::unique_ptr<PipelineProcess> PipelineProcess::start(const std::filesystem::path& program, const std::vector<std::string>& arguments,
		const std::filesystem::path& logFile, std::string& error)
	{
		error.clear();
		std::error_code ec;
		std::filesystem::create_directories(logFile.parent_path(), ec);
		if (ec) {
			error = "Cannot make the folder " + pathToUtf8(logFile.parent_path()) + ".";
			return nullptr;
		}
		SECURITY_ATTRIBUTES inheritable{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
		Handle log{ CreateFileW(logFile.c_str(), FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			&inheritable, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr) };
		if (!log.valid()) {
			error = "Cannot write " + pathToUtf8(logFile) + ": " + windowsError(GetLastError());
			return nullptr;
		}
		SYSTEMTIME now{};
		GetLocalTime(&now);
		char when[64];
		std::snprintf(when, sizeof(when), "%04d-%02d-%02dT%02d:%02d:%02d", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
		std::string heading = std::string("\r\n==== ") + when + " started from Lazuli\r\n" +
			windowsCommandLine(pathToUtf8(program), arguments) + "\r\n";
		DWORD written = 0;
		WriteFile(log.value, heading.data(), (DWORD)heading.size(), &written, nullptr);

		Started started;
		std::string reason;
		if (!startHidden(program, arguments, log.value, started, reason)) {
			error = "Cannot start " + pathToUtf8(program) + ": " + reason;
			return nullptr;
		}
		std::unique_ptr<PipelineProcess> out{ new PipelineProcess() };
		out->_process = started.process;
		out->_job = started.job;
		out->_processId = started.id;
		out->_logFile = logFile;
		return out;
	}

	PipelineProcess::~PipelineProcess()
	{
		if (_job) {
			CloseHandle(_job);
		}
		if (_process) {
			CloseHandle(_process);
		}
	}

	bool PipelineProcess::isRunning() const
	{
		return WaitForSingleObject(_process, 0) == WAIT_TIMEOUT;
	}

	bool PipelineProcess::waitFor(uint32_t milliseconds) const
	{
		return WaitForSingleObject(_process, milliseconds) == WAIT_OBJECT_0;
	}

	std::optional<uint32_t> PipelineProcess::exitCode() const
	{
		DWORD code = 0;
		if (isRunning() || !GetExitCodeProcess(_process, &code)) {
			return std::nullopt;
		}
		return code;
	}

	bool PipelineProcess::forceStop()
	{
		if (_job) {
			return TerminateJobObject(_job, 1) != FALSE;
		}
		//the group could not be made, so only the program itself is known to be ours
		return TerminateProcess(_process, 1) != FALSE;
	}

	bool requestPipelineStop(const std::filesystem::path& processingFolder)
	{
		std::ofstream out(processingFolder / "stop.request", std::ios::binary);
		out << "stop\n";
		out.close();
		return !out.fail();
	}

	bool pipelineStopRequested(const std::filesystem::path& processingFolder)
	{
		return isFile(processingFolder / "stop.request");
	}

	PipelineExitMessage describePipelineExit(uint32_t exitCode, bool afterForceStop)
	{
		if (afterForceStop) {
			return { true, "The run was ended by force. Tiles that were finished are kept, and Resume continues from there." };
		}
		switch (exitCode) {
		case 0:
			return { false, "Finished. Every tile is done or holds no data." };
		case 1:
			return { true, "The run could not start, or stopped on an error that affects all of it. See the log." };
		case 2:
			return { true, "Finished, but some tiles failed or some input files are damaged. They are listed below." };
		case 3:
			return { false, "Stopped as asked. Resume continues with the tiles that are left." };
		default: {
			char code[32];
			std::snprintf(code, sizeof(code), exitCode > 255 ? "0x%08X" : "%u", exitCode);
			return { true, std::string("The pipeline program ended unexpectedly (code ") + code +
				"). Finished tiles are kept, and Resume continues from there. See the log." };
		}
		}
	}

	std::string readFileTail(const std::filesystem::path& file, size_t maxBytes)
	{
		Handle handle{ CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr) };
		LARGE_INTEGER size{};
		if (!handle.valid() || !GetFileSizeEx(handle.value, &size)) {
			return "";
		}
		LARGE_INTEGER from{};
		from.QuadPart = std::max<LONGLONG>(0, size.QuadPart - (LONGLONG)maxBytes);
		SetFilePointerEx(handle.value, from, nullptr, FILE_BEGIN);
		std::string text((size_t)(size.QuadPart - from.QuadPart), '\0');
		DWORD got = 0;
		if (!ReadFile(handle.value, text.data(), (DWORD)text.size(), &got, nullptr)) {
			return "";
		}
		text.resize(got);
		if (from.QuadPart > 0) {
			size_t lineEnd = text.find('\n');
			text.erase(0, lineEnd == std::string::npos ? 0 : lineEnd + 1);
		}
		return text;
	}
}
