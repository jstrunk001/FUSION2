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
}
