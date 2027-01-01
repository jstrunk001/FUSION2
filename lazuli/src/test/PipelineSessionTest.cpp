#include"test_pch.hpp"
#include"..\utils\PipelineSession.hpp"
#include<fstream>
#include<thread>
#define NOMINMAX
#include<windows.h>

namespace lazuli {

	namespace {
		//the tab's own logic, with the stand-in for pipeline.exe, without drawing anything
		class PipelineSessionTest : public ::testing::Test {
		protected:
			std::filesystem::path base;
			std::unique_ptr<PipelineSession> session;

			void SetUp() override {
				base = std::filesystem::temp_directory_path() / ("lazuli session " + std::to_string(GetCurrentProcessId()) + "_" +
					::testing::UnitTest::GetInstance()->current_test_info()->name());
				std::filesystem::create_directories(base / "in");
				std::filesystem::create_directories(base / "tools");
				std::filesystem::copy_file(std::filesystem::path(PIPELINE_STAND_IN_DIR) / "pipeline.exe", base / "tools" / "pipeline.exe");
				for (const PipelineStageSpec& stage : pipelineStages()) {
					std::ofstream(base / "tools" / (stage.name + ".exe")) << "x";
				}
				session = makeSession();
				session->settings.input = pathToUtf8(base / "in");
				session->settings.output = pathToUtf8(base / "out");
				session->settings.threads = "2";
			}
			void TearDown() override {
				session.reset();
				std::error_code ec;
				std::filesystem::remove_all(base, ec);
			}
			std::unique_ptr<PipelineSession> makeSession() {
				return std::make_unique<PipelineSession>(base / "tools", nullptr, 20);
			}
			void pretend(const std::string& text) {
				std::ofstream(base / "in" / "stand_in.txt") << text;
			}
			template<class CONDITION>
			bool waitUntil(CONDITION condition) {
				for (int i = 0; i < 1000; ++i) {
					session->update();
					if (condition()) {
						return true;
					}
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
				}
				return false;
			}
			bool waitUntilPossible(PipelineAction action) {
				bool possible = waitUntil([&] { return session->whyNot(action).empty(); });
				EXPECT_TRUE(possible) << session->whyNot(action);
				return possible;
			}
			bool waitUntilEnded() {
				return waitUntil([&] { return !session->isRunning() && session->message().text.size() && session->snapshot()
					&& session->snapshot()->info.state != RunState::running; });
			}
		};
	}

	TEST_F(PipelineSessionTest, previewStartStopResume) {
		pretend("stage_ms=40\n");
		ASSERT_TRUE(waitUntilPossible(PipelineAction::plan));
		EXPECT_TRUE(session->usesOwnToolsFolder());
		EXPECT_FALSE(session->hasRun());
		ASSERT_TRUE(session->launch(PipelineAction::plan));
		ASSERT_TRUE(waitUntil([&] { return !session->isRunning() && session->snapshot() && session->snapshot()->counts.total == 12; }));
		EXPECT_FALSE(session->hasRun());

		ASSERT_TRUE(session->launch(PipelineAction::run)) << session->message().text;
		ASSERT_TRUE(waitUntil([&] { return session->snapshot()->counts.done >= 1; }));
		EXPECT_TRUE(session->isRunning());
		EXPECT_FALSE(session->whyNot(PipelineAction::run).empty());
		EXPECT_FALSE(session->whyNot(PipelineAction::rebuild).empty());
		EXPECT_TRUE(session->canForceStop());
		EXPECT_TRUE(session->stop());
		EXPECT_TRUE(session->isStopping());
		ASSERT_TRUE(waitUntilEnded());
		EXPECT_EQ(session->snapshot()->info.state, RunState::stopped);
		EXPECT_NE(session->message().text.find("Stopped"), std::string::npos);
		EXPECT_TRUE(session->hasRun());

		ASSERT_TRUE(session->launch(PipelineAction::run));
		ASSERT_TRUE(waitUntil([&] { return session->snapshot()->info.state == RunState::finished; }));
		EXPECT_EQ(session->snapshot()->counts.done, 12u);
	}

	TEST_F(PipelineSessionTest, stopRightAfterStartIsNotLost) {
		pretend("stage_ms=200\n");
		ASSERT_TRUE(waitUntilPossible(PipelineAction::run));
		ASSERT_TRUE(session->launch(PipelineAction::run));
		//the program removes stop.request when it starts, so this first request can vanish
		EXPECT_TRUE(session->stop());
		ASSERT_TRUE(waitUntilEnded());
		EXPECT_EQ(session->snapshot()->info.state, RunState::stopped);
	}

	TEST_F(PipelineSessionTest, forceStopThenResume) {
		pretend("stage_ms=100\n");
		ASSERT_TRUE(waitUntilPossible(PipelineAction::run));
		ASSERT_TRUE(session->launch(PipelineAction::run));
		ASSERT_TRUE(waitUntil([&] { return session->snapshot() && session->snapshot()->counts.done >= 1; }));
		EXPECT_TRUE(session->forceStop());
		ASSERT_TRUE(waitUntil([&] { return session->snapshot()->processStatus == RunProcessStatus::crashed; }));
		EXPECT_FALSE(session->canForceStop());
		EXPECT_EQ(session->snapshot()->counts.running, 0u);
		ASSERT_TRUE(waitUntilPossible(PipelineAction::run));
		ASSERT_TRUE(session->launch(PipelineAction::run)) << session->message().text;
		ASSERT_TRUE(waitUntil([&] { return session->snapshot()->info.state == RunState::finished; }));
	}

	TEST_F(PipelineSessionTest, openingAnEarlierRun) {
		pretend("fail=tile_0002\n");
		session->settings.options["cellsize"] = "2";
		ASSERT_TRUE(waitUntilPossible(PipelineAction::run));
		ASSERT_TRUE(session->launch(PipelineAction::run));
		ASSERT_TRUE(waitUntilEnded());
		EXPECT_TRUE(session->message().isProblem);
		PipelineSettings used = session->settings;

		//a new start of Lazuli, and the output folder was moved in the meantime
		session = makeSession();
		std::filesystem::rename(base / "out", base / "moved");
		EXPECT_FALSE(session->open(base / "in"));
		ASSERT_TRUE(session->open(base / "moved"));
		used.output = pathToUtf8(base / "moved");
		EXPECT_EQ(session->settings, used);
		EXPECT_FALSE(session->isWatchOnly());
		ASSERT_TRUE(waitUntilPossible(PipelineAction::retryFailed));
		ASSERT_TRUE(session->launch(PipelineAction::retryFailed));
		ASSERT_TRUE(waitUntil([&] { return session->snapshot()->info.state == RunState::finished; }));
		EXPECT_EQ(session->snapshot()->counts.failed, 0u);
		EXPECT_FALSE(session->whyNot(PipelineAction::retryFailed).empty());
	}

	TEST_F(PipelineSessionTest, unreadableRunIsLeftAlone) {
		const std::filesystem::path processing = base / "out" / "_processing";
		std::filesystem::create_directories(base / "out");
		std::filesystem::copy(std::filesystem::path(TESTDATA_INPUT_DIR) / "run_folders" / "other_format", processing);
		auto countFiles = [&] {
			return std::distance(std::filesystem::directory_iterator(processing), std::filesystem::directory_iterator());
		};
		const auto before = countFiles();
		ASSERT_TRUE(waitUntil([&] { return session->snapshot() && session->snapshot()->cannotRead.size(); }));
		for (PipelineAction action : { PipelineAction::run, PipelineAction::rebuild, PipelineAction::plan, PipelineAction::retryFailed }) {
			EXPECT_FALSE(session->whyNot(action).empty());
			EXPECT_FALSE(session->launch(action));
		}
		EXPECT_NE(session->statusText().find("cannot be read"), std::string::npos);
		EXPECT_FALSE(session->stop());
		EXPECT_EQ(countFiles(), before);

		//opening it by hand shows it without taking over its settings, and choosing another output folder leaves it
		session->settings.output = pathToUtf8(base / "elsewhere");
		session->update();
		PipelineSettings mine = session->settings;
		EXPECT_TRUE(session->open(base / "out"));
		EXPECT_EQ(session->settings, mine);
		EXPECT_TRUE(session->isWatchOnly());
		EXPECT_EQ(session->folder(), processing);
		session->settings.output = pathToUtf8(base / "new");
		EXPECT_TRUE(waitUntilPossible(PipelineAction::run));
	}

	TEST_F(PipelineSessionTest, lazuliBlockRunsAreWatchOnly) {
		const std::filesystem::path sample = std::filesystem::path(TESTDATA_INPUT_DIR) / "run_folders" / "finished";
		std::filesystem::copy(sample, base / "blocks");
		std::ifstream in(sample / "run_info.json", std::ios::binary);
		std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
		text.replace(text.find("\"FUSION2\""), 9, "\"Lazuli\"");
		std::ofstream(base / "blocks" / "run_info.json", std::ios::binary | std::ios::trunc) << text;
		ASSERT_TRUE(session->open(base / "blocks"));
		ASSERT_TRUE(waitUntil([&] { return session->snapshot() && session->snapshot()->counts.total > 0; }));
		EXPECT_TRUE(session->isWatchOnly());
		EXPECT_FALSE(session->whyNot(PipelineAction::run).empty());
	}

	TEST_F(PipelineSessionTest, settingsFile) {
		session->settings.options["cellsize"] = "2";
		EXPECT_TRUE(session->saveSettings(base / "s.ini"));
		auto other = makeSession();
		EXPECT_FALSE(other->loadSettings(base / "none.ini"));
		EXPECT_TRUE(other->loadSettings(base / "s.ini"));
		EXPECT_EQ(other->settings, session->settings);
	}
}
