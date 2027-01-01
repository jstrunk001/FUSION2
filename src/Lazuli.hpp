#pragma once
#ifndef LP_LAZULI_H
#define LP_LAZULI_H

#include"utils/LazuliOSSpecific.hpp"
#include"utils/EmbeddedRuntimeData.hpp"
#include"run/LazuliController.hpp"
#include"run/BlockRunner.hpp"
#include"parameters/LazuliGui.hpp"
#include"parameters/LazuliParameters.hpp"
#include"run/AllHandlers.hpp"


namespace lazuli {

	void logGDALErrors(CPLErr eErrClass, CPLErrorNum nError, const char* pszErrorMsg) {
		LazuliLogger::getLogger().logWarning(pszErrorMsg);
	}

	void logProjErrors(void* v, int i, const char* c) {
		LazuliLogger::getLogger().logWarning(c);
	}

	template<class PARAMETER>
	void addModParameterToGui(const std::string& name) {
		LazuliGui<LazuliController>::singleton().addModParameter<PARAMETER>(name);
	}

	template<class HANDLER>
	void modProductBehavior(HANDLER* newBehavior) {
		HandlerRegistrar::replaceHandlerWithMod<HANDLER>(newBehavior);
	}

#ifdef _WIN32
	// True if anything written to the output reaches a console, a file or another program
	bool hasOutputStream() {
		HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
		return out != nullptr && out != INVALID_HANDLE_VALUE;
	}

	// True if the output goes to a console window rather than to a file or another program
	bool isConsoleOutput() {
		return hasOutputStream() && GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_CHAR;
	}
#endif

	int lazuliUnifiedMain(std::vector<std::string> args) {
		if (!args.size()) {
			args.push_back("--help");
		}

#ifndef NDEBUG
		CPLSetErrorHandler(&logGDALErrors);
		proj_log_func(ProjContextByThread::get(), nullptr, &logProjErrors);
#else
		CPLSetErrorHandler(silenceGDALErrors);
		proj_log_level(ProjContextByThread::get(), PJ_LOG_NONE);
#endif
		std::filesystem::path runtimeDir = resolveRuntimeDataDir(executableFilePath());
		setProjDirectory(runtimeDir.string(), nullptr);
		CPLSetConfigOption("GDAL_DATA",
			(runtimeDir / "gdal-data").string().c_str());

		//init things in the correct order; handlers are dependent on parameters
		setParameterManager(new LazuliParameters());
        ParameterManager& pm = parameterManager();
		pm.reset();
        HandlerRegistrar::get().initHandlers();


		using pr = LazuliParameters::ParseResults;
		pr parsed = pm.parseArgs(args);
		pm.importBoostAndUpdateUnits();
		if (parsed == pr::invalidOpts) {
			lazuliCout << "Error parsing command line\n";
#ifdef _WIN32
			if (!hasOutputStream()) {
				// started from the desktop: nobody would see the message
				std::string message = "Lazuli cannot start.";
				for (const auto& m : LazuliLogger::getLogger().errorMessages()) {
					message += "\n\n" + m;
				}
				MessageBoxA(nullptr, message.c_str(), "Lazuli", MB_OK | MB_ICONERROR);
			}
#endif
			return 1;
		}
		else if (parsed == pr::helpPrinted) {
			return 0;
		}
		else if (parsed == pr::guiRequested) {
			LazuliGui<LazuliController>::singleton().renderFullGui();
			return 0;
		}

		if (pm.blockSize() > 0 && !pm.isBlockChild()) {
			return runInBlocks(args);
		}

		LazuliController lc;
		try {
			if (!lc.processFullArea()) {
				lazuliCout << "Run Failed\n";
				return lc.exitCode() == 0 ? 1 : lc.exitCode();
			}
		}
		catch (const std::exception& e) {
			lazuliCerr << e.what() << "\n";
			lazuliCout << "Run Aborted\n";
			return 1;
		}
		catch (...) {
			lazuliCerr << "Unknown Error\n";
			lazuliCout << "Run Aborted\n";
			return 1;
		}

		if (lc.exitCode() == 2) {
			lazuliCout << "Run finished, but with failures. See processingLog.txt in the output folder.\n";
		}
		return lc.exitCode();
	}

	int lazuliMain(int argc, char* argv[]) {
		std::vector<std::string> args;
		for (int i = 1; i < argc; ++i) { //starting from 1 to skip the exe location, to match the WinMain entry
			args.push_back(std::string(argv[i]));
		}
		return lazuliUnifiedMain(args);
	}

#ifdef _WIN32
	void pressEnter() {
		INPUT ip{};
		// Set up a generic keyboard event.
		ip.type = INPUT_KEYBOARD;
		ip.ki.wScan = 0; // hardware scan code for key
		ip.ki.time = 0;
		ip.ki.dwExtraInfo = 0;

		// Send the "Enter" key
		ip.ki.wVk = 0x0D; // virtual-key code for the "Enter" key
		ip.ki.dwFlags = 0; // 0 for key press
		SendInput(1, &ip, sizeof(INPUT));

		// Release the "Enter" key
		ip.ki.dwFlags = KEYEVENTF_KEYUP; // KEYEVENTF_KEYUP for key release
		SendInput(1, &ip, sizeof(INPUT));
	}


	int APIENTRY lazuliWinMain(
		_In_ HINSTANCE hInstance,
		_In_opt_ HINSTANCE hPrevInstance,
		_In_ LPSTR lpCmdLine,
		_In_ int nShowCmd) {

		bool commandLine = AttachConsole(ATTACH_PARENT_PROCESS);
		std::array<char, 30> oldTitle = std::array<char, 30>();
		if (commandLine) {
			//lazuli was run from the command line
			GetConsoleTitle(oldTitle.data(), (DWORD)oldTitle.size());
			SetConsoleTitle("Lazuli");

			lazuliCout = LazuliWindowsWriter(&std::cout, GetStdHandle(STD_OUTPUT_HANDLE));
			lazuliCerr = LazuliWindowsWriter(&std::cerr, GetStdHandle(STD_ERROR_HANDLE));
		}

		std::vector<std::string> args = boost::program_options::split_winmain(lpCmdLine);
		if (!commandLine) {
			args.push_back("--gui");
		}
		int result = lazuliUnifiedMain(args);
		if (commandLine) {
			SetConsoleTitle(oldTitle.data());
			// the command prompt does not wait for a windowed program, so it has already shown
			// its next prompt; the key press brings up a fresh one. A script that collects the
			// output needs no key press, and it could land in any window.
			if (isConsoleOutput()) {
				pressEnter();
			}
			FreeConsole();
		}

		return result;
	}
#endif
}

#endif