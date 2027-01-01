#include"test_pch.hpp"
#include"..\parameters\PipelineTab.hpp"
#include"..\imgui\imgui_internal.h"
#include<chrono>
#include<fstream>
#include<thread>
#define NOMINMAX
#include<windows.h>

namespace lazuli {

	namespace {
		//Draws the tab without a window, and gives it mouse positions and clicks of its own, so the buttons are
		//tested as a user meets them while the computer's real mouse is left alone.
		class PipelineTabTest : public ::testing::Test {
		protected:
			std::filesystem::path base;
			std::unique_ptr<PipelineTab> tab;
			inline static std::string clipboard;
			ImVec2 mouse{ -1, -1 };

			void SetUp() override {
				base = std::filesystem::temp_directory_path() / ("lazuli tab " + std::to_string(GetCurrentProcessId()) + "_" +
					::testing::UnitTest::GetInstance()->current_test_info()->name());
				std::filesystem::create_directories(base / "in");
				std::filesystem::create_directories(base / "tools");
				std::filesystem::copy_file(std::filesystem::path(PIPELINE_STAND_IN_DIR) / "pipeline.exe", base / "tools" / "pipeline.exe");
				for (const PipelineStageSpec& stage : pipelineStages()) {
					std::ofstream(base / "tools" / (stage.name + ".exe")) << "x";
				}
				ImGui::CreateContext();
				ImGuiIO& io = ImGui::GetIO();
				io.IniFilename = nullptr;
				io.DisplaySize = ImVec2(1300, 900);
				io.SetClipboardTextFn = [](void*, const char* text) { clipboard += text; };
				unsigned char* pixels;
				int width, height;
				io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
			}
			void TearDown() override {
				tab.reset();
				ImGui::DestroyContext();
				std::error_code ec;
				std::filesystem::remove_all(base, ec);
			}

			void openTab(const std::filesystem::path& runFolder) {
				SetEnvironmentVariableW(L"LAZULI_PIPELINE_RUN_FOLDER", runFolder.c_str());
				tab = std::make_unique<PipelineTab>(base / "tools");
				frame();
				SetEnvironmentVariableW(L"LAZULI_PIPELINE_RUN_FOLDER", nullptr);
				frame();
			}

			//draws once and returns all text on the screen
			std::string frame() {
				ImGuiIO& io = ImGui::GetIO();
				io.DeltaTime = 1.f / 60.f;
				io.AddMousePosEvent(mouse.x, mouse.y);
				ImGui::NewFrame();
				clipboard.clear();
				ImGui::LogToClipboard(); //ends by itself with the first window or tooltip that is completed
				ImGui::SetNextWindowPos(ImVec2(0, 0));
				ImGui::SetNextWindowSize(io.DisplaySize);
				ImGui::Begin("window", nullptr, ImGuiWindowFlags_NoDecoration);
				if (ImGui::BeginTabBar("tabs")) {
					if (ImGui::BeginTabItem("Another tab")) {
						ImGui::EndTabItem();
					}
					tab->renderTabItem();
					ImGui::EndTabBar();
				}
				ImGui::End();
				ImGui::Render();
				return clipboard;
			}
			std::string frameAt(float x, float y) {
				mouse = ImVec2(x, y);
				frame();
				return frame();
			}
			void click() {
				ImGui::GetIO().AddMouseButtonEvent(0, true);
				frame();
				ImGui::GetIO().AddMouseButtonEvent(0, false);
				frame();
				frame();
			}
			//moves along the row of buttons until the button's tooltip shows
			bool pointAtButton(const std::string& tooltip) {
				for (float y = 30; y < 90; y += 12) {
					for (float x = 480; x < 1290; x += 20) {
						if (frameAt(x, y).find(tooltip) != std::string::npos) {
							return true;
						}
					}
				}
				return false;
			}
			bool waitForText(const std::string& text) {
				mouse = ImVec2(-1, -1);
				for (int i = 0; i < 1000; ++i) {
					if (frame().find(text) != std::string::npos) {
						return true;
					}
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
				}
				return false;
			}
			//a finished run with two failed tiles, made before the tab opens
			void makeRun(const std::string& pretend) {
				std::ofstream(base / "in" / "stand_in.txt") << pretend;
				PipelineSettings s;
				s.input = pathToUtf8(base / "in");
				s.output = pathToUtf8(base / "out");
				s.stages = { "groundfilter", "canopymodel" };
				std::filesystem::create_directories(base / "out" / "_processing");
				std::string error;
				auto process = PipelineProcess::start(base / "tools" / "pipeline.exe", pipelineArguments(s, PipelineAction::run), base / "log.txt", error);
				ASSERT_TRUE(process) << error;
				ASSERT_TRUE(process->waitFor(30000));
			}
			ImGuiWindow* popup(const char* name) {
				ImGuiWindow* window = ImGui::FindWindowByName(name);
				return window && window->Active ? window : nullptr;
			}
			void clickFirstPopupButton(const char* name) {
				ImGuiWindow* window = popup(name);
				ASSERT_TRUE(window);
				mouse = ImVec2(window->Pos.x + 20, window->Pos.y + window->Size.y - ImGui::GetStyle().WindowPadding.y - ImGui::GetFrameHeight() / 2);
				frame();
				click();
			}
			std::string stateFile() {
				std::ifstream in(base / "out" / "_processing" / "pipeline_state.csv");
				return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
			}
		};
	}

	TEST_F(PipelineTabTest, failedTilesAreListedAndRetried) {
		makeRun("fail=tile_0003,tile_0007\n");
		openTab(base / "out");
		ASSERT_TRUE(waitForText("Finished, with failed tiles"));
		std::string text = frame();
		EXPECT_NE(text.find("Failed tiles (2)"), std::string::npos);
		EXPECT_NE(text.find("tile_0007"), std::string::npos);
		EXPECT_NE(text.find("out of memory"), std::string::npos);
		ASSERT_TRUE(pointAtButton("Process only the tiles that failed."));
		click();
		EXPECT_TRUE(waitForText("Failed tiles (0)"));
		EXPECT_TRUE(waitForText("Every tile is done"));
		//started runs are remembered for the next time
		EXPECT_TRUE(std::filesystem::exists(base / "tools" / "lazulipipeline.ini"));
	}

	TEST_F(PipelineTabTest, rebuildAsksFirst) {
		makeRun("");
		openTab(base / "out");
		ASSERT_TRUE(waitForText("Finished."));
		const std::string before = stateFile();
		ASSERT_TRUE(pointAtButton("Start over and redo every tile."));
		click();
		ASSERT_TRUE(popup("Rebuild"));
		EXPECT_TRUE(waitForText("including 12 that are finished"));
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		EXPECT_EQ(stateFile(), before); //nothing happens until it is confirmed
		clickFirstPopupButton("Rebuild");
		EXPECT_FALSE(popup("Rebuild"));
		EXPECT_TRUE(waitForText("Every tile is done"));
		EXPECT_NE(stateFile(), before);
	}

	TEST_F(PipelineTabTest, forceStopAsksFirst) {
		makeRun("fail=tile_0003\n");
		std::ofstream(base / "in" / "stand_in.txt") << "stage_ms=3000\n";
		openTab(base / "out");
		ASSERT_TRUE(waitForText("Finished, with"));
		ASSERT_TRUE(pointAtButton("Process only the tiles that failed."));
		click();
		ASSERT_TRUE(waitForText("Running since"));
		ASSERT_TRUE(pointAtButton("End the run now."));
		click();
		ASSERT_TRUE(popup("Force stop"));
		clickFirstPopupButton("Force stop");
		EXPECT_TRUE(waitForText("ended by force"));
	}

	TEST_F(PipelineTabTest, mapShowsTileDetailsZoomsAndPans) {
		makeRun("fail=tile_0003\n");
		openTab(base / "out");
		ASSERT_TRUE(waitForText("Finished, with"));
		//the map is 4 by 3 tiles; look for the failed tile under the pointer
		std::string found;
		for (float y = 130; y < 600 && found.empty(); y += 20) {
			for (float x = 490; x < 1290 && found.empty(); x += 20) {
				std::string text = frameAt(x, y);
				if (text.find("Status: Failed") != std::string::npos) {
					found = text;
				}
			}
		}
		EXPECT_NE(found.find("Stage: canopymodel"), std::string::npos);
		EXPECT_NE(found.find("log.txt"), std::string::npos);

		//zoomed in on the tile, a step that crossed to the next tile before stays on this one
		for (int i = 0; i < 20; ++i) {
			ImGui::GetIO().AddMouseWheelEvent(0, 1);
			frame();
		}
		EXPECT_NE(frameAt(mouse.x + 200 > 1290 ? mouse.x - 200 : mouse.x + 200, mouse.y).find("Status: Failed"), std::string::npos);
	}

	TEST_F(PipelineTabTest, unreadableRunHasNoActions) {
		std::filesystem::copy(std::filesystem::path(TESTDATA_INPUT_DIR) / "run_folders" / "other_format", base / "other");
		openTab(base / "other");
		EXPECT_TRUE(waitForText("cannot be read"));
		for (const char* tooltip : { "Process the tiles that are not", "Start processing.", "Start over", "Process only", "Work out the tiles" }) {
			EXPECT_FALSE(pointAtButton(tooltip)) << tooltip;
		}
	}

	TEST_F(PipelineTabTest, aHundredThousandTilesDrawQuickly) {
		std::filesystem::create_directories(base / "large");
		std::ofstream tiles(base / "large" / "tiles.csv"), state(base / "large" / "pipeline_state.csv");
		std::ifstream sample(std::filesystem::path(TESTDATA_INPUT_DIR) / "run_folders" / "finished" / "pipeline_state.csv");
		std::filesystem::copy_file(std::filesystem::path(TESTDATA_INPUT_DIR) / "run_folders" / "finished" / "run_info.json", base / "large" / "run_info.json");
		std::string header;
		std::getline(sample, header);
		state << header << "\n";
		tiles << "tile,min_x,min_y,max_x,max_y\n";
		for (int i = 0; i < 100000; ++i) {
			int x = (i % 400) * 1000, y = (i / 400) * 1000;
			tiles << "tile_" << i << "," << x << "," << y << "," << x + 1000 << "," << y + 1000 << "\n";
		}
		tiles.close();
		state.close();
		openTab(base / "large");
		ASSERT_TRUE(waitForText("of 100,000 tiles"));
		auto start = std::chrono::steady_clock::now();
		constexpr int frames = 50;
		for (int i = 0; i < frames; ++i) {
			frameAt(900.f + i, 300.f);
		}
		double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / (2 * frames);
		std::cout << "[   INFO   ] drawing 100,000 tiles takes " << ms << " ms per frame\n";
		EXPECT_LT(ms, 50);
	}
}
