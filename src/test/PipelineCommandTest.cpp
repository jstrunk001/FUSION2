#include"test_pch.hpp"
#include"..\utils\PipelineCommand.hpp"
#include"..\utils\RunFolder.hpp"
#include<algorithm>
#include<fstream>
#include<set>
#define NOMINMAX
#include<windows.h>
#include<shellapi.h>

namespace lazuli {

	namespace {
		PipelineSettings typicalSettings() {
			PipelineSettings s;
			s.input = "D:\\las tiles";
			s.output = "D:\\out";
			s.stages = { "groundfilter", "canopymodel", "canopymaxima" };
			s.options = { {"cellsize", "1"}, {"minht", "2"} };
			return s;
		}

		//what Windows gives a program started with this command line
		std::vector<std::string> readBack(const std::string& commandLine) {
			int count = 0;
			LPWSTR* list = CommandLineToArgvW(pathFromUtf8(commandLine).c_str(), &count);
			std::vector<std::string> out;
			for (int i = 0; i < count; ++i) {
				out.push_back(pathToUtf8(std::filesystem::path(list[i])));
			}
			LocalFree(list);
			return out;
		}

		bool mentions(const std::vector<std::string>& messages, const std::string& text) {
			return std::any_of(messages.begin(), messages.end(), [&](const std::string& m) { return m.find(text) != std::string::npos; });
		}
	}

	TEST(PipelineCommandTest, typicalCommand) {
		EXPECT_EQ(pipelineArguments(typicalSettings(), PipelineAction::run), (std::vector<std::string>{
			"/pipeline:groundfilter,canopymodel,canopymaxima", "/input:D:\\las tiles", "/output:D:\\out",
				"/tilesize:1000,1000", "/buffer:50", "/threads:4", "/cellsize:1", "/minht:2"}));
		EXPECT_EQ(pipelineArguments(typicalSettings(), PipelineAction::retryFailed).back(), "/retryfailed");
		EXPECT_EQ(pipelineArguments(typicalSettings(), PipelineAction::rebuild).back(), "/rebuild");
		EXPECT_EQ(pipelineArguments(typicalSettings(), PipelineAction::plan).back(), "/plan");
	}

	TEST(PipelineCommandTest, pathsAreCleaned) {
		PipelineSettings s = typicalSettings();
		s.input = " \"D:/las tiles/\" ";
		s.output = "E:\\";
		auto args = pipelineArguments(s, PipelineAction::run);
		EXPECT_EQ(args[1], "/input:D:\\las tiles");
		EXPECT_EQ(args[2], "/output:E:\\");
		EXPECT_EQ(pipelineProcessingFolder(s), "E:\\_processing");
		s.processingFolder = "F:\\work\\";
		EXPECT_EQ(pipelineProcessingFolder(s), "F:\\work");
	}

	TEST(PipelineCommandTest, onlyOptionsOfChosenStages) {
		PipelineSettings s = typicalSettings();
		s.stages = { "groundfilter" };
		s.options = { {"minht", "3"}, {"cellsize", "2"}, {"merge", "true"}, {"first", "true"}, {"extent", "1, 2, 3, 4"}, {"zshift", "-5"}, {"class", ""} };
		auto args = pipelineArguments(s, PipelineAction::run);
		std::set<std::string> set(args.begin(), args.end());
		EXPECT_TRUE(set.contains("/cellsize:2"));
		EXPECT_TRUE(set.contains("/zshift:-5"));
		EXPECT_TRUE(set.contains("/merge"));
		EXPECT_TRUE(set.contains("/extent:1,2,3,4"));
		EXPECT_FALSE(set.contains("/minht:3"));
		EXPECT_FALSE(set.contains("/first"));
		EXPECT_FALSE(set.contains("/class:"));
	}

	TEST(PipelineCommandTest, quotingSurvivesWindows) {
		const std::vector<std::string> args = { "plain", "", "with space", "C:\\ends with\\", "a\"b", "a\\\"b", "\\\\server\\x y\\\\", "tab\there",
			"/input:D:\\for\xC3\xAAt \xE6\xA3\xAE\\", "a&b|c", "100%", "trailing\\" };
		auto back = readBack(windowsCommandLine("C:\\Program Files\\FUSION2\\pipeline.exe", args));
		ASSERT_EQ(back.size(), args.size() + 1);
		EXPECT_EQ(back[0], "C:\\Program Files\\FUSION2\\pipeline.exe");
		for (size_t i = 0; i < args.size(); ++i) {
			EXPECT_EQ(back[i + 1], args[i]);
		}
		EXPECT_EQ(quoteWindowsArgument("/tilesize:1000,1000"), "/tilesize:1000,1000");
		EXPECT_EQ(powerShellCommandLine("C:\\p.exe", { "/input:D:\\Bob's" }), "& 'C:\\p.exe' '/input:D:\\Bob''s'");
	}

	TEST(PipelineCommandTest, stageChainRules) {
		EXPECT_EQ(checkStageChain({ "groundfilter", "canopymodel", "canopymaxima", "treeseg" }, false), "");
		EXPECT_EQ(checkStageChain({ "thindata", "filterdata", "gridmetrics" }, false), "");
		EXPECT_EQ(checkStageChain({ "canopymaxima", "treeseg" }, true), "");
		EXPECT_NE(checkStageChain({}, false), "");
		EXPECT_NE(checkStageChain({ "canopymaxima" }, false), "");
		EXPECT_NE(checkStageChain({ "filterdata", "canopymaxima" }, false), "");
		EXPECT_NE(checkStageChain({ "canopymodel" }, true), "");
		EXPECT_NE(checkStageChain({ "nosuchstage" }, false), "");
		EXPECT_NE(checkStageChain({ "canopymodel", "canopymodel" }, false), "");
	}

	TEST(PipelineCommandTest, everyStageOptionIsInTheTable) {
		std::set<std::string> names;
		for (const PipelineStageSpec& stage : pipelineStages()) {
			EXPECT_TRUE(names.insert(stage.name).second) << stage.name;
			for (const PipelineStageOption& option : stage.options) {
				EXPECT_NE(findPipelineOption(option.name), nullptr) << stage.name << " " << option.name;
			}
		}
		EXPECT_EQ(describeOptionDefault("cellsize", { "groundfilter", "canopymodel" }), "1");
		EXPECT_EQ(describeOptionDefault("cellsize", { "canopymodel", "gridmetrics" }), "canopymodel 1, gridmetrics 10");
	}

	TEST(PipelineCommandTest, problemsAreFound) {
		EXPECT_TRUE(checkPipelineSettings(typicalSettings(), false).errors.empty());
		EXPECT_TRUE(checkPipelineSettings(typicalSettings(), false).warnings.empty());

		PipelineSettings s = typicalSettings();
		s.input = "";
		s.output = "out";
		s.tileWidth = "ten";
		s.threads = "0";
		s.buffer = "-1";
		s.options["cellsize"] = "0";
		s.options["extent"] = "1,2,3";
		auto problems = checkPipelineSettings(s, false);
		EXPECT_EQ(problems.errors.size(), 7u);
		EXPECT_TRUE(mentions(problems.errors, "input"));
		EXPECT_TRUE(mentions(problems.errors, "full path"));
		EXPECT_TRUE(mentions(problems.errors, "4 numbers"));

		s = typicalSettings();
		s.stages = { "canopymodel" };
		s.options["cellsize"] = "3";
		problems = checkPipelineSettings(s, false);
		EXPECT_TRUE(problems.errors.empty());
		EXPECT_TRUE(mentions(problems.warnings, "no ground model"));
		EXPECT_TRUE(mentions(problems.warnings, "whole number of cells"));
		s.ground = "D:\\dtm.tif";
		s.options["cellsize"] = "0.5";
		EXPECT_TRUE(checkPipelineSettings(s, false).warnings.empty());
	}

	TEST(PipelineCommandTest, settingsFromARecordedCommand) {
		PipelineSettings s = typicalSettings();
		s.tileHeight = "500";
		s.ground = "D:\\g.tif";
		s.options["merge"] = "true";
		EXPECT_EQ(settingsFromArguments(pipelineArguments(s, PipelineAction::rebuild)), s);

		//a program path first, the other two option forms, an option without a control, and run-once options
		PipelineSettings other = settingsFromArguments({ "C:\\FUSION2\\pipeline.exe", "--input=D:\\a", "-output", "D:\\b", "/tool:gridmetrics",
			"/tiles:tile_0001,tile_0002", "/cleanup", "/first", "/retryfailed", "/REBUILD", "/toolsdir:C:\\FUSION2" });
		EXPECT_EQ(other.input, "D:\\a");
		EXPECT_EQ(other.output, "D:\\b");
		EXPECT_EQ(other.stages, std::vector<std::string>{"gridmetrics"});
		EXPECT_EQ(other.options, (std::map<std::string, std::string>{ {"first", "true"}}));
		EXPECT_EQ(other.extraArguments, (std::vector<std::string>{"/tiles:tile_0001,tile_0002", "/cleanup"}));
		auto again = pipelineArguments(other, PipelineAction::run);
		EXPECT_EQ(std::count(again.begin(), again.end(), "/rebuild"), 0);
		EXPECT_EQ(std::count(again.begin(), again.end(), "/cleanup"), 1);
	}

	TEST(PipelineCommandTest, settingsAreSavedAndLoaded) {
		PipelineSettings s = typicalSettings();
		s.toolsFolder = "C:\\tools = new\\";
		s.input = "D:\\for\xC3\xAAt";
		s.options["outcrs"] = "EPSG:32610";
		s.extraArguments = { "/cleanup" };
		EXPECT_EQ(pipelineSettingsFromIni(pipelineSettingsToIni(s)), s);
	}

	TEST(PipelineCommandTest, rasterInputIsRecognized) {
		auto folder = std::filesystem::temp_directory_path() / ("lazuli_raster_input_" + std::to_string(GetCurrentProcessId()));
		std::filesystem::create_directories(folder);
		EXPECT_FALSE(pipelineInputIsRaster(folder));
		std::ofstream(folder / "a.TIF") << "x";
		EXPECT_TRUE(pipelineInputIsRaster(folder));
		std::ofstream(folder / "b.laz") << "x";
		EXPECT_FALSE(pipelineInputIsRaster(folder));
		EXPECT_TRUE(pipelineInputIsRaster(folder / "a.TIF"));
		std::filesystem::remove_all(folder);
	}
}
