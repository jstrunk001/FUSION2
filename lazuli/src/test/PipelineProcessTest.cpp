#include"test_pch.hpp"
#include"..\utils\PipelineCommand.hpp"
#include"..\utils\PipelineProcess.hpp"
#include"..\utils\RunFolder.hpp"
#include<chrono>
#include<fstream>
#include<thread>
#define NOMINMAX
#include<windows.h>

namespace lazuli {

	namespace {
		//starts the stand-in for pipeline.exe (src/test/pipeline_stand_in) in a folder with a space and a letter outside ASCII
		class PipelineProcessTest : public ::testing::Test {
		protected:
			std::filesystem::path base;
			PipelineSettings settings;
			std::filesystem::path processing;
			std::filesystem::path program = std::filesystem::path(PIPELINE_STAND_IN_DIR) / "pipeline.exe";

			void SetUp() override {
				base = std::filesystem::temp_directory_path() / pathFromUtf8("lazuli pip\xC3\xA9line " + std::to_string(GetCurrentProcessId()) + "_" +
					::testing::UnitTest::GetInstance()->current_test_info()->name());
				std::filesystem::remove_all(base);
				std::filesystem::create_directories(base / "in");
				settings.input = pathToUtf8(base / "in") + "\\";
				settings.output = pathToUtf8(base / "out");
				settings.stages = { "groundfilter", "canopymodel" };
				settings.threads = "2";
				processing = pathFromUtf8(pipelineProcessingFolder(settings));
			}
			void TearDown() override {
				std::error_code ec;
				std::filesystem::remove_all(base, ec);
			}
			void pretend(const std::string& text) {
				std::ofstream(base / "in" / "stand_in.txt") << text;
			}
			std::unique_ptr<PipelineProcess> start(PipelineAction action) {
				std::string error;
				auto process = PipelineProcess::start(program, pipelineArguments(settings, action), processing / "pipeline_output.txt", error);
				EXPECT_NE(process, nullptr) << error;
				return process;
			}
			//runs to the end and returns the exit code
			uint32_t run(PipelineAction action) {
				auto process = start(action);
				if (!process || !process->waitFor(30000)) {
					ADD_FAILURE() << "did not finish";
					return UINT32_MAX;
				}
				return process->exitCode().value_or(UINT32_MAX);
			}
			std::shared_ptr<const RunSnapshot> look() {
				return RunFolderReader(processing).poll();
			}
			template<class CONDITION>
			bool waitUntil(CONDITION condition) {
				for (int i = 0; i < 500; ++i) {
					if (condition()) {
						return true;
					}
					std::this_thread::sleep_for(std::chrono::milliseconds(20));
				}
				return false;
			}
		};

		bool processAlive(DWORD id) {
			HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, id);
			bool alive = h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
			if (h) {
				CloseHandle(h);
			}
			return alive;
		}
	}

	TEST_F(PipelineProcessTest, toolsFolder) {
		PipelineTools tools = inspectPipelineTools(PIPELINE_STAND_IN_DIR);
		EXPECT_TRUE(tools.found);
		EXPECT_EQ(tools.missing.size(), pipelineStages().size());
		EXPECT_FALSE(inspectPipelineTools(base).found);

		//the running program's own folder comes before the remembered one
		std::filesystem::create_directories(base / "a");
		std::filesystem::create_directories(base / "b");
		EXPECT_TRUE(findPipelineToolsFolder(base / "a", base / "b").empty());
		std::ofstream(base / "b" / "pipeline.exe") << "x";
		EXPECT_EQ(findPipelineToolsFolder(base / "a", base / "b"), base / "b");
		std::ofstream(base / "a" / "pipeline.exe") << "x";
		EXPECT_EQ(findPipelineToolsFolder(base / "a", base / "b"), base / "a");

		std::ofstream(base / "a" / "build_info.txt") << "FUSION2 tools v0.0.9-20270101\nBuilt: today\n";
		std::ofstream(base / "a" / "gridmetrics.exe") << "x";
		tools = inspectPipelineTools(base / "a");
		tools.program.leadingArguments = { "pipeline" };
		PipelineLaunch launch = pipelineLaunch(tools, settings, PipelineAction::plan);
		EXPECT_EQ(launch.program, base / "a" / "pipeline.exe");
		EXPECT_EQ(launch.arguments.front(), "pipeline");
		EXPECT_EQ(std::vector<std::string>(launch.arguments.begin() + 1, launch.arguments.end()), pipelineArguments(settings, PipelineAction::plan));
		EXPECT_EQ(tools.version, "0.0.9-20270101");
		EXPECT_EQ(tools.missing.size(), pipelineStages().size() - 1);
	}

	TEST_F(PipelineProcessTest, argumentsArriveUnchanged) {
		settings.options = { {"minz", "-5"}, {"class", "~7,18"} };
		settings.stages = { "filterdata" };
		EXPECT_EQ(run(PipelineAction::run), 0u);
		std::ifstream in(processing / "arguments.txt", std::ios::binary);
		std::vector<std::string> received;
		std::string line;
		while (std::getline(in, line)) {
			received.push_back(line);
		}
		EXPECT_EQ(received, pipelineArguments(settings, PipelineAction::run));
		std::string log = readFileTail(processing / "pipeline_output.txt", 4096);
		EXPECT_NE(log.find("started from Lazuli"), std::string::npos);
		EXPECT_NE(log.find("Pretend run finished"), std::string::npos);
	}

	TEST_F(PipelineProcessTest, planWritesTilesOnly) {
		EXPECT_EQ(run(PipelineAction::plan), 0u);
		auto s = look();
		EXPECT_EQ(s->info.state, RunState::planned);
		EXPECT_EQ(s->counts.pending, 12u);
		EXPECT_FALSE(s->hasState);
	}

	TEST_F(PipelineProcessTest, cannotStart) {
		settings.input = pathToUtf8(base / "nowhere");
		EXPECT_EQ(run(PipelineAction::run), 1u);
		EXPECT_NE(readFileTail(processing / "pipeline_output.txt", 4096).find("does not exist"), std::string::npos);
		std::string error;
		EXPECT_EQ(PipelineProcess::start(base / "none.exe", {}, processing / "log.txt", error), nullptr);
		EXPECT_NE(error.find("Cannot start"), std::string::npos);
	}

	TEST_F(PipelineProcessTest, failuresThenRetry) {
		pretend("fail=tile_0003,tile_0007\nno_data=tile_0001\n");
		EXPECT_EQ(run(PipelineAction::run), 2u);
		auto s = look();
		EXPECT_EQ(s->info.state, RunState::finishedWithFailures);
		EXPECT_EQ(s->counts.failed, 2u);
		EXPECT_EQ(s->counts.noData, 1u);
		EXPECT_EQ(s->counts.done, 9u);
		EXPECT_EQ(run(PipelineAction::retryFailed), 0u);
		s = look();
		EXPECT_EQ(s->counts.failed, 0u);
		EXPECT_EQ(s->counts.done, 11u);
	}

	TEST_F(PipelineProcessTest, damagedInputIsReported) {
		pretend("damaged=C:\\b.laz\n");
		EXPECT_EQ(run(PipelineAction::run), 2u);
		auto s = look();
		EXPECT_EQ(s->counts.failed, 0u);
		ASSERT_EQ(s->badInputFiles.size(), 1u);
		EXPECT_EQ(s->badInputFiles[0].pointsRead, 412);
	}

	TEST_F(PipelineProcessTest, stopThenResume) {
		pretend("stage_ms=60\n");
		auto process = start(PipelineAction::run);
		ASSERT_NE(process, nullptr);
		EXPECT_FALSE(process->exitCode().has_value());
		ASSERT_TRUE(waitUntil([&] { return look()->counts.done >= 2; }));
		EXPECT_EQ(look()->processStatus, RunProcessStatus::alive); //the real check, on a real process
		EXPECT_EQ(look()->info.processId, process->processId());
		EXPECT_TRUE(requestPipelineStop(processing));
		ASSERT_TRUE(process->waitFor(10000));
		EXPECT_EQ(process->exitCode(), 3u);
		EXPECT_FALSE(pipelineStopRequested(processing));
		auto s = look();
		EXPECT_EQ(s->info.state, RunState::stopped);
		EXPECT_EQ(s->counts.running, 0u);
		EXPECT_LT(s->counts.done, 12u);
		EXPECT_EQ(run(PipelineAction::run), 0u);
		EXPECT_EQ(look()->counts.done, 12u);
	}

	TEST_F(PipelineProcessTest, crashThenResume) {
		pretend("crash_after=5\nstage_ms=10\n");
		uint32_t code = run(PipelineAction::run);
		EXPECT_EQ(code, 0xC0000005u);
		EXPECT_TRUE(describePipelineExit(code, false).isProblem);
		auto s = look();
		EXPECT_EQ(s->processStatus, RunProcessStatus::crashed);
		EXPECT_EQ(s->counts.running, 0u);
		EXPECT_GE(s->counts.done, 5u);
		pretend("");
		EXPECT_EQ(run(PipelineAction::run), 0u);
		s = look();
		EXPECT_EQ(s->counts.done, 12u);
		EXPECT_EQ(s->malformedRows, 1u); //the line the crash cut short
	}

	TEST_F(PipelineProcessTest, forceStopEndsTheWholeTreeOnly) {
		pretend("stage_ms=500\nchild=1\n");
		auto process = start(PipelineAction::run);
		ASSERT_NE(process, nullptr);
		//a second program of the same name that must be left alone
		std::string error;
		auto bystander = PipelineProcess::start(program, { "/wait:20000" }, base / "bystander.txt", error);
		ASSERT_NE(bystander, nullptr);
		DWORD child = 0;
		ASSERT_TRUE(waitUntil([&] { std::ifstream(processing / "child.pid") >> child; return child != 0; }));
		EXPECT_TRUE(processAlive(child));
		EXPECT_TRUE(process->forceStop());
		EXPECT_TRUE(process->waitFor(5000));
		EXPECT_TRUE(waitUntil([&] { return !processAlive(child); }));
		EXPECT_TRUE(bystander->isRunning());
		EXPECT_EQ(look()->processStatus, RunProcessStatus::crashed);
		bystander->forceStop();
	}

	TEST_F(PipelineProcessTest, runContinuesAfterLettingGo) {
		pretend("stage_ms=100\n");
		DWORD id = 0;
		{
			auto process = start(PipelineAction::run);
			ASSERT_NE(process, nullptr);
			id = process->processId();
		}
		EXPECT_TRUE(processAlive(id));
		EXPECT_TRUE(waitUntil([&] { return look()->info.state == RunState::finished; }));
		EXPECT_EQ(look()->counts.done, 12u);
	}

	TEST_F(PipelineProcessTest, exitMessages) {
		EXPECT_FALSE(describePipelineExit(0, false).isProblem);
		EXPECT_TRUE(describePipelineExit(1, false).isProblem);
		EXPECT_TRUE(describePipelineExit(2, false).isProblem);
		EXPECT_FALSE(describePipelineExit(3, false).isProblem);
		EXPECT_NE(describePipelineExit(1, true).text.find("force"), std::string::npos);
	}

	TEST(RealPipelineIntegrationTest, RealPipelinePlanStartStopAndResume) {
		auto readEnv = [](const char* name) -> std::string {
#ifdef _WIN32
			char* buf = nullptr;
			size_t len = 0;
			if (_dupenv_s(&buf, &len, name) != 0 || !buf) {
				return {};
			}
			std::string val(buf);
			free(buf);
			return val;
#else
			const char* val = std::getenv(name);
			return val ? std::string(val) : std::string();
#endif
		};
		const std::string toolsEnv = readEnv("FUSION2_REAL_TOOLS_DIR");
		const std::string lidarEnv = readEnv("FUSION2_REAL_LIDAR_DIR");
		if (toolsEnv.empty() || lidarEnv.empty()) {
			GTEST_SKIP() << "Set FUSION2_REAL_TOOLS_DIR and FUSION2_REAL_LIDAR_DIR to run real pipeline.exe integration test";
		}

		const std::filesystem::path toolsDir(toolsEnv);
		const std::filesystem::path lidarSource(lidarEnv);
		ASSERT_EQ(findPipelineToolsFolder(toolsDir, {}), toolsDir);
		ASSERT_TRUE(findPipelineProgram(toolsDir).found);
		PipelineTools tools = inspectPipelineTools(toolsDir);
		ASSERT_TRUE(tools.found);
		EXPECT_TRUE(tools.missing.empty());

		const std::filesystem::path work = std::filesystem::temp_directory_path() /
			pathFromUtf8("fusion2_real_pipe_" + std::to_string(GetCurrentProcessId()));
		std::filesystem::remove_all(work);

		// Pick one point file if given a folder, so example clips from distant
		// areas do not span a huge empty tile grid.
		std::filesystem::path lidarInput = lidarSource;
		if (std::filesystem::is_directory(lidarSource)) {
			std::filesystem::create_directories(work / "in");
			for (const auto& entry : std::filesystem::directory_iterator(lidarSource)) {
				if (entry.is_regular_file() && entry.path().extension() == ".laz") {
					lidarInput = work / "in" / entry.path().filename();
					std::filesystem::copy_file(entry.path(), lidarInput);
					break;
				}
			}
			ASSERT_TRUE(std::filesystem::is_regular_file(lidarInput));
		}

		PipelineSettings real;
		real.toolsFolder = pathToUtf8(toolsDir);
		real.input = pathToUtf8(lidarInput);
		real.output = pathToUtf8(work / "out");
		real.stages = { "groundfilter", "canopymodel" };
		real.tileWidth = "80";
		real.tileHeight = "80";
		real.buffer = "20";
		real.threads = "1";
		real.options["cellsize"] = "2";
		const std::filesystem::path procDir = pathFromUtf8(pipelineProcessingFolder(real));

		// 1. Plan
		{
			PipelineLaunch launch = pipelineLaunch(tools, real, PipelineAction::plan);
			std::string error;
			auto proc = PipelineProcess::start(launch.program, launch.arguments, procDir / "plan_out.txt", error);
			ASSERT_NE(proc, nullptr) << error;
			ASSERT_TRUE(proc->waitFor(60000));
			EXPECT_EQ(proc->exitCode().value_or(UINT32_MAX), 0u);
			auto snap = RunFolderReader(procDir).poll();
			EXPECT_EQ(snap->info.state, RunState::planned);
			EXPECT_TRUE(snap->tiles != nullptr);
			EXPECT_GE(snap->tiles ? snap->tiles->size() : 0u, 4u);
		}

		// 2. Start and stop mid-run with stop.request (or verify clean finish if fast)
		bool stoppedMidRun = false;
		{
			PipelineLaunch launch = pipelineLaunch(tools, real, PipelineAction::run);
			std::string error;
			auto proc = PipelineProcess::start(launch.program, launch.arguments, procDir / "run_out.txt", error);
			ASSERT_NE(proc, nullptr) << error;
			bool sentStop = false;
			RunFolderReader reader(procDir);
			for (int i = 0; i < 600 && proc->isRunning(); ++i) {
				auto snap = reader.poll();
				if (!sentStop && snap->counts.done >= 1) {
					ASSERT_TRUE(requestPipelineStop(procDir));
					sentStop = true;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
			}
			ASSERT_TRUE(proc->waitFor(120000));
			uint32_t exitCode = proc->exitCode().value_or(UINT32_MAX);
			if (sentStop && exitCode == 3u) {
				stoppedMidRun = true;
				EXPECT_EQ(reader.poll()->info.state, RunState::stopped);
			}
			else {
				EXPECT_EQ(exitCode, 0u);
			}
		}

		// 3. Resume (if stopped) and verify final finished state and VRT output
		if (stoppedMidRun) {
			PipelineLaunch launch = pipelineLaunch(tools, real, PipelineAction::run);
			std::string error;
			auto proc = PipelineProcess::start(launch.program, launch.arguments, procDir / "resume_out.txt", error);
			ASSERT_NE(proc, nullptr) << error;
			ASSERT_TRUE(proc->waitFor(180000));
			EXPECT_EQ(proc->exitCode().value_or(UINT32_MAX), 0u);
		}

		auto finalSnap = RunFolderReader(procDir).poll();
		EXPECT_EQ(finalSnap->info.state, RunState::finished);
		EXPECT_EQ(finalSnap->counts.failed, 0u);
		EXPECT_GE(finalSnap->counts.done, 1u);
		EXPECT_TRUE(std::filesystem::exists(work / "out" / "canopymodel.vrt"));

		std::error_code ec;
		std::filesystem::remove_all(work, ec);
	}
}
