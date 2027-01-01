#include"test_pch.hpp"
#include"..\utils\RunFolder.hpp"
#include<chrono>
#include<ctime>
#include<fstream>
#include<sstream>
#include<thread>
#define NOMINMAX
#include<windows.h>

namespace lazuli {

	namespace {
		//stands in for the computer name and process list
		class FakeChecker : public RunProcessChecker {
		public:
			bool sameComputer = true;
			bool exists = true;
			bool isThisComputer(const std::string&) const override { return sameComputer; }
			bool processExists(uint32_t, const std::string&) const override { return exists; }
		};

		std::filesystem::path sample(const std::string& name) {
			return std::filesystem::path(TESTDATA_INPUT_DIR) / "run_folders" / name;
		}

		//a copy of a sample folder that a test may change
		class RunFolderTest : public ::testing::Test {
		protected:
			std::filesystem::path folder;
			std::shared_ptr<FakeChecker> checker = std::make_shared<FakeChecker>();

			void SetUp() override {
				folder = std::filesystem::temp_directory_path() / ("lazuli_run_folder_" + std::to_string(GetCurrentProcessId()) + "_" +
					::testing::UnitTest::GetInstance()->current_test_info()->name());
				std::filesystem::remove_all(folder);
				std::filesystem::create_directories(folder);
			}
			void TearDown() override {
				std::error_code ec;
				std::filesystem::remove_all(folder, ec);
			}
			void copySample(const std::string& name) {
				std::filesystem::copy(sample(name), folder, std::filesystem::copy_options::recursive);
			}
			void write(const std::string& name, const std::string& text, bool append = false) {
				std::ofstream(folder / name, std::ios::binary | (append ? std::ios::app : std::ios::trunc)) << text;
			}
			std::string read(const std::string& name) {
				std::ifstream in(folder / name, std::ios::binary);
				std::stringstream ss;
				ss << in.rdbuf();
				return ss.str();
			}
		};

		std::string row(const std::string& tile, const std::string& stage, const std::string& status, const std::string& started = "2026-12-30T10:00:30") {
			return tile + "," + stage + "," + status + ",p.tif,0," + started + ",2026-12-30T10:00:40,k1,i1,\n";
		}
	}

	TEST_F(RunFolderTest, finishedRun) {
		auto s = RunFolderReader(sample("finished"), checker).poll();
		EXPECT_TRUE(s->hasRunInfo);
		EXPECT_TRUE(s->cannotRead.empty());
		EXPECT_EQ(s->info.state, RunState::finished);
		EXPECT_EQ(s->processStatus, RunProcessStatus::notRunning);
		EXPECT_EQ(s->counts.total, 6u);
		EXPECT_EQ(s->counts.done, 6u);
		EXPECT_DOUBLE_EQ(s->percentDone, 100.);
		EXPECT_FALSE(s->secondsLeft.has_value());
		EXPECT_EQ(s->malformedRows, 0u);
		EXPECT_TRUE(s->notes.empty());
		EXPECT_EQ(s->inputFilesRead, 1u);
		EXPECT_TRUE(s->badInputFiles.empty());
		ASSERT_EQ(s->tiles->size(), 6u);
		EXPECT_EQ((*s->tiles)[3].name, "tile_0004");
		EXPECT_DOUBLE_EQ((*s->tiles)[3].minY, 4400000.);
		EXPECT_DOUBLE_EQ((*s->tiles)[3].maxY, 4400500.);
	}

	TEST_F(RunFolderTest, runInfoFields) {
		auto info = readRunInfo(sample("finished"));
		ASSERT_TRUE(info.has_value());
		EXPECT_EQ(info->formatVersion, 1);
		EXPECT_EQ(info->engine, "FUSION2");
		EXPECT_EQ(info->engineVersion, "0.0.9");
		EXPECT_EQ(info->processId, 4321u);
		EXPECT_EQ(info->computer, "TEST-PC");
		EXPECT_EQ(info->stages, (std::vector<std::string>{"groundfilter", "canopymodel", "canopymaxima"}));
		ASSERT_GE(info->command.size(), 2u);
		EXPECT_EQ(info->command[1], "/input:D:\\las tiles");
		ASSERT_EQ(info->settings.size(), 3u);
		EXPECT_EQ(info->settings[1].second, "2");
		EXPECT_EQ(info->settings[2].second, "true");
		EXPECT_DOUBLE_EQ(info->grid.tileSizeY, 500.);
		EXPECT_TRUE(info->grid.fixedTiles);
		EXPECT_EQ(info->crsWkt, "PROJCRS[\"NAD83 / UTM zone 10N\"]");
	}

	TEST_F(RunFolderTest, runningRunWithTimeLeft) {
		double start = *localSeconds("2026-12-30T10:00:00");
		auto s = RunFolderReader(sample("running"), checker).poll(start + 30);
		EXPECT_EQ(s->processStatus, RunProcessStatus::alive);
		EXPECT_EQ(s->counts.done, 3u);
		EXPECT_EQ(s->counts.running, 2u);
		EXPECT_EQ(s->counts.pending, 1u);
		EXPECT_EQ(s->details[3].status, RunTileStatus::running);
		EXPECT_EQ(s->stageNames[s->details[3].stage], "canopymodel");
		EXPECT_DOUBLE_EQ(s->percentDone, 50.);
		//3 tiles in 30 seconds, 3 to go
		ASSERT_TRUE(s->secondsLeft.has_value());
		EXPECT_DOUBLE_EQ(*s->secondsLeft, 30.);
	}

	TEST_F(RunFolderTest, crashedRun) {
		checker->exists = false;
		auto s = RunFolderReader(sample("crashed"), checker).poll();
		EXPECT_EQ(s->processStatus, RunProcessStatus::crashed);
		EXPECT_EQ(s->counts.done, 2u);
		//the tile it was working on counts as unfinished
		EXPECT_EQ(s->counts.running, 0u);
		EXPECT_EQ(s->counts.pending, 4u);
		EXPECT_FALSE(s->secondsLeft.has_value());
	}

	TEST_F(RunFolderTest, otherComputerCannotBeChecked) {
		checker->sameComputer = false;
		checker->exists = false;
		auto s = RunFolderReader(sample("crashed"), checker).poll();
		EXPECT_EQ(s->processStatus, RunProcessStatus::otherComputer);
		EXPECT_EQ(s->counts.running, 1u);
	}

	TEST_F(RunFolderTest, crashIsNoticedWithoutAnyFileChange) {
		RunFolderReader reader(sample("running"), checker);
		EXPECT_EQ(reader.poll()->processStatus, RunProcessStatus::alive);
		checker->exists = false;
		auto s = reader.poll();
		EXPECT_EQ(s->processStatus, RunProcessStatus::crashed);
		EXPECT_EQ(s->counts.running, 0u);
	}

	TEST_F(RunFolderTest, realProcessCheck) {
		RunProcessChecker real;
		wchar_t name[256];
		DWORD size = 256;
		ASSERT_TRUE(GetComputerNameW(name, &size));
		EXPECT_TRUE(real.isThisComputer(pathToUtf8(std::filesystem::path(name))));
		EXPECT_FALSE(real.isThisComputer("no-such-computer-name"));
		std::time_t now = std::time(nullptr);
		auto text = [](std::time_t t) {
			std::tm tm{};
			localtime_s(&tm, &t);
			char buffer[32];
			std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S", &tm);
			return std::string(buffer);
		};
		EXPECT_TRUE(real.processExists(GetCurrentProcessId(), text(now)));
		//this process did not exist two days ago, so a run from then had another process with this number
		EXPECT_FALSE(real.processExists(GetCurrentProcessId(), text(now - 2 * 86400)));
		EXPECT_FALSE(real.processExists(0, text(now)));
	}

	TEST_F(RunFolderTest, cutOffLines) {
		RunFolderReader reader(sample("cut_off_line"), checker);
		auto s = reader.poll();
		//tile 3: its failed row was cut short inside a quoted message, and the done row after it must still be read
		EXPECT_EQ(s->details[2].status, RunTileStatus::pending);
		ASSERT_GE(s->details[2].stage, 0);
		EXPECT_EQ(s->stageNames[s->details[2].stage], "groundfilter");
		EXPECT_EQ(s->malformedRows, 1u);
		//tile 4: a whole message with a line break in it
		EXPECT_EQ(s->details[3].status, RunTileStatus::failed);
		EXPECT_EQ(s->details[3].message, "Two lines:\nsecond, \"quoted\" line");
		//tile 5: the last line has no line break, so it is not read
		EXPECT_EQ(s->details[4].status, RunTileStatus::pending);
		EXPECT_EQ(s->details[4].stage, -1);
	}

	TEST_F(RunFolderTest, lastLineIsReadOnceComplete) {
		copySample("running");
		RunFolderReader reader(folder, checker);
		reader.poll();
		write("pipeline_state.csv", "tile_0006,groundfilter,fail", true);
		EXPECT_EQ(reader.poll()->counts.failed, 0u);
		write("pipeline_state.csv", "ed,p.tif,7,2026-12-30T10:00:30,2026-12-30T10:00:31,k1,i1,\"broken, ", true);
		EXPECT_EQ(reader.poll()->counts.failed, 0u);
		write("pipeline_state.csv", "file\"\n", true);
		auto s = reader.poll();
		EXPECT_EQ(s->counts.failed, 1u);
		EXPECT_EQ(s->details[5].message, "broken, file");
		EXPECT_EQ(s->details[5].exitCode, 7);
		EXPECT_EQ(s->malformedRows, 0u);
	}

	TEST_F(RunFolderTest, failuresAndDamagedInput) {
		auto s = RunFolderReader(sample("failures"), checker).poll();
		EXPECT_EQ(s->info.state, RunState::finishedWithFailures);
		EXPECT_EQ(s->counts.failed, 1u);
		EXPECT_EQ(s->counts.done, 5u); //tile 6 failed first and was done on a later try
		ASSERT_EQ(s->failedTiles.size(), 1u);
		EXPECT_EQ((*s->tiles)[s->failedTiles[0]].name, "tile_0005");
		EXPECT_EQ(s->details[4].message, "The program ended with code 1, \"out of memory\"");
		EXPECT_EQ(s->inputFilesRead, 4u);
		ASSERT_EQ(s->badInputFiles.size(), 2u);
		EXPECT_EQ(s->badInputFiles[0].pointsExpected, 2000);
		EXPECT_EQ(s->badInputFiles[0].pointsRead, 815);
		EXPECT_EQ(s->badInputFiles[1].status, "unreadable");
		EXPECT_EQ(s->badInputFiles[1].pointsExpected, -1);
	}

	TEST_F(RunFolderTest, tilesWithoutData) {
		auto s = RunFolderReader(sample("no_data"), checker).poll();
		EXPECT_EQ(s->counts.done, 4u);
		EXPECT_EQ(s->counts.noData, 2u);
		EXPECT_EQ(s->counts.failed, 0u);
		EXPECT_DOUBLE_EQ(s->percentDone, 100.);
	}

	TEST_F(RunFolderTest, otherFormatsAreNotRead) {
		auto s = RunFolderReader(sample("other_format"), checker).poll();
		EXPECT_NE(s->cannotRead.find("expected columns"), std::string::npos);
		EXPECT_EQ(s->counts.total, 0u);
		EXPECT_TRUE(s->tiles->empty());

		copySample("finished");
		EXPECT_TRUE(RunFolderReader(folder, checker).poll()->cannotRead.empty());
		std::string info = read("run_info.json");
		info.replace(info.find("\"format_version\": 1"), 19, "\"format_version\": 2");
		write("run_info.json", info);
		s = RunFolderReader(folder, checker).poll();
		EXPECT_NE(s->cannotRead.find("format version 2"), std::string::npos);
		EXPECT_EQ(s->counts.total, 0u);
		std::filesystem::remove(folder / "run_info.json");
		EXPECT_NE(RunFolderReader(folder, checker).poll()->cannotRead.find("missing"), std::string::npos);
	}

	TEST_F(RunFolderTest, plannedRun) {
		auto s = RunFolderReader(sample("planned"), checker).poll();
		EXPECT_EQ(s->info.state, RunState::planned);
		EXPECT_FALSE(s->hasState);
		EXPECT_EQ(s->counts.pending, 6u);
	}

	TEST_F(RunFolderTest, missingFolder) {
		auto s = RunFolderReader(folder / "nowhere", checker).poll();
		EXPECT_FALSE(s->folderExists);
		EXPECT_TRUE(s->cannotRead.empty());
		EXPECT_EQ(s->counts.total, 0u);
	}

	TEST_F(RunFolderTest, filesThatAppearLater) {
		RunFolderReader reader(folder, checker);
		EXPECT_EQ(reader.poll()->counts.total, 0u);
		copySample("finished");
		EXPECT_EQ(reader.poll()->counts.done, 6u);
	}

	TEST_F(RunFolderTest, readsOnlyWhatWasAdded) {
		copySample("running");
		RunFolderReader reader(folder, checker);
		auto first = reader.poll();
		uint64_t before = reader.bytesRead();
		EXPECT_EQ(reader.poll(), first); //nothing changed, so the same copy comes back
		EXPECT_EQ(reader.bytesRead(), before);
		std::string added = row("tile_0006", "groundfilter", "done");
		write("pipeline_state.csv", added, true);
		auto second = reader.poll();
		EXPECT_EQ(reader.bytesRead(), before + added.size());
		EXPECT_NE(second, first);
		EXPECT_EQ(second->tiles, first->tiles); //tile places are not copied again
		EXPECT_EQ(first->details[5].stage, -1); //a copy handed out earlier does not change
	}

	TEST_F(RunFolderTest, restartedRunIsReadAgain) {
		copySample("finished");
		RunFolderReader reader(folder, checker);
		EXPECT_EQ(reader.poll()->counts.done, 6u);
		std::string header = read("pipeline_state.csv");
		header.resize(header.find('\n') + 1);
		//shorter than before
		write("pipeline_state.csv", header + row("tile_0001", "groundfilter", "failed"));
		auto s = reader.poll();
		EXPECT_EQ(s->counts.done, 0u);
		EXPECT_EQ(s->counts.failed, 1u);
		//replaced by a longer one between two polls
		std::string longer = header;
		for (int i = 0; i < 40; ++i) {
			longer += row("tile_0002", "groundfilter", "done");
		}
		write("pipeline_state.csv", longer);
		s = reader.poll();
		EXPECT_EQ(s->counts.failed, 0u);
		EXPECT_EQ(s->counts.pending, 6u);
	}

	TEST_F(RunFolderTest, leftoverRunningRowsOfAnEarlierRun) {
		copySample("crashed");
		//the same folder, resumed a minute after the run that left tile 3 as running
		std::string info = read("run_info.json");
		size_t at = info.find("2026-12-30T10:00:00");
		ASSERT_NE(at, std::string::npos);
		info.replace(at, 19, "2026-12-30T10:01:30");
		write("run_info.json", info);
		RunFolderReader reader(folder, checker);
		EXPECT_EQ(reader.poll()->counts.running, 0u);
		write("pipeline_state.csv", row("tile_0003", "groundfilter", "running", "2026-12-30T10:01:31"), true);
		EXPECT_EQ(reader.poll()->counts.running, 1u);
	}

	TEST_F(RunFolderTest, stagesNoLongerInTheChainAreIgnored) {
		copySample("finished");
		write("pipeline_state.csv", row("tile_0001", "gridmetrics", "failed"), true);
		auto s = RunFolderReader(folder, checker).poll();
		EXPECT_EQ(s->counts.failed, 0u);
		EXPECT_EQ(s->counts.done, 6u);
	}

	TEST_F(RunFolderTest, unknownColumnsAndOrder) {
		copySample("planned");
		write("pipeline_state.csv", "extra,status,tile,message,stage,settings_key,input_key,started_at,finished_at,exit_code,output_path\r\n"
			"?,done,tile_0002,hello,groundfilter,k,i,2026-12-30T10:00:01,2026-12-30T10:00:02,0,p\r\n"
			"?,sleeping,tile_0003,,groundfilter,k,i,,,0,p\r\n");
		auto s = RunFolderReader(folder, checker).poll();
		EXPECT_TRUE(s->cannotRead.empty());
		ASSERT_EQ(s->details.size(), 6u);
		EXPECT_EQ(s->details[1].message, "hello");
		EXPECT_EQ(s->malformedRows, 1u);
	}

	TEST_F(RunFolderTest, lockedFilesKeepTheLastStatus) {
		copySample("running");
		RunFolderReader reader(folder, checker);
		EXPECT_EQ(reader.poll()->counts.done, 3u);
		write("pipeline_state.csv", row("tile_0006", "groundfilter", "failed"), true);
		HANDLE lock = CreateFileW((folder / "pipeline_state.csv").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		ASSERT_NE(lock, INVALID_HANDLE_VALUE);
		auto s = reader.poll();
		EXPECT_EQ(s->counts.done, 3u);
		EXPECT_EQ(s->counts.failed, 0u);
		CloseHandle(lock);
		EXPECT_EQ(reader.poll()->counts.failed, 1u);
	}

	TEST_F(RunFolderTest, badRunInfoKeepsTheLastOne) {
		copySample("finished");
		RunFolderReader reader(folder, checker);
		reader.poll();
		write("run_info.json", "{\"format_version\": 1, \"stat");
		auto s = reader.poll();
		EXPECT_TRUE(s->hasRunInfo);
		EXPECT_EQ(s->counts.done, 6u);
		EXPECT_EQ(s->notes.size(), 1u);
	}

	TEST_F(RunFolderTest, findsTheProcessingFolder) {
		std::filesystem::create_directories(folder / "_processing");
		EXPECT_TRUE(findProcessingFolder(folder).empty());
		std::filesystem::copy(sample("finished"), folder / "_processing");
		EXPECT_EQ(findProcessingFolder(folder), folder / "_processing");
		EXPECT_EQ(findProcessingFolder(folder / "_processing"), folder / "_processing");
	}

	TEST_F(RunFolderTest, watcherDeliversUpdates) {
		copySample("running");
		RunFolderWatcher watcher(checker, 20);
		EXPECT_EQ(watcher.snapshot(), nullptr);
		watcher.watch(folder);
		auto waitFor = [&](auto condition) {
			for (int i = 0; i < 500; ++i) {
				auto s = watcher.snapshot();
				if (s && condition(*s)) {
					return true;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
			return false;
		};
		EXPECT_TRUE(waitFor([](const RunSnapshot& s) { return s.counts.done == 3; }));
		write("pipeline_state.csv", row("tile_0006", "groundfilter", "failed"), true);
		EXPECT_TRUE(waitFor([](const RunSnapshot& s) { return s.counts.failed == 1; }));
		watcher.watch(sample("finished"));
		EXPECT_TRUE(waitFor([](const RunSnapshot& s) { return s.counts.done == 6; }));
	}

	TEST_F(RunFolderTest, durations) {
		EXPECT_EQ(describeDuration(20), "less than a minute");
		EXPECT_EQ(describeDuration(600), "about 10 min");
		EXPECT_EQ(describeDuration(12000), "about 3 h 20 min");
		EXPECT_EQ(describeDuration(86400 * 3.5), "about 3.5 days");
	}

	TEST_F(RunFolderTest, hundredThousandTiles) {
		using Clock = std::chrono::steady_clock;
		auto ms = [](Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); };
		copySample("running");
		const int side = 320, nTile = 100000;
		{
			std::ofstream tiles(folder / "tiles.csv", std::ios::binary);
			tiles << "tile,min_x,min_y,max_x,max_y\n";
			std::ofstream state(folder / "pipeline_state.csv", std::ios::binary);
			state << "tile,stage,status,output_path,exit_code,started_at,finished_at,settings_key,input_key,message\n";
			for (int i = 0; i < nTile; ++i) {
				std::string name = "tile_" + std::to_string(i);
				tiles << name << "," << (i % side) * 1000 << "," << (i / side) * 1000 << "," << (i % side + 1) * 1000 << "," << (i / side + 1) * 1000 << "\n";
				if (i < 90000) {
					for (const char* stage : { "groundfilter", "canopymodel", "canopymaxima" }) {
						state << row(name, stage, "running") << row(name, stage, "done");
					}
				}
			}
		}
		RunFolderReader reader(folder, checker);
		auto start = Clock::now();
		auto s = reader.poll();
		double first = ms(start);
		EXPECT_EQ(s->counts.total, 100000u);
		EXPECT_EQ(s->counts.done, 90000u);
		EXPECT_EQ(s->counts.pending, 10000u);

		write("pipeline_state.csv", row("tile_95000", "groundfilter", "failed"), true);
		start = Clock::now();
		s = reader.poll();
		double update = ms(start);
		EXPECT_EQ(s->counts.failed, 1u);

		start = Clock::now();
		reader.poll();
		double idle = ms(start);
		std::cout << "[   INFO   ] 100,000 tiles, 540,000 rows: first read " << first << " ms, update " << update << " ms, no change " << idle << " ms\n";
		EXPECT_LT(first, 15000);
		EXPECT_LT(update, 1000);
		EXPECT_LT(idle, 100);
	}
}
