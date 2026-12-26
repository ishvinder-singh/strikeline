#include "view/panels.h"

#include <gtest/gtest.h>
#include <imgui.h>
#include <implot.h>

#include <cstddef>
#include <string>

#include "apps/scenario.h"
#include "base/time.h"
#include "journal/journal.h"
#include "sim/maker_client.h"
#include "sim/simulator.h"
#include "view/playback.h"
#include "view/setup.h"
#include "view/view_state.h"

namespace strikeline {
namespace {

// ImGui without a window. It builds the triangles, and nobody draws them.
class Screen {
 public:
  Screen() {
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1440, 860);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    SetColors();
  }
  ~Screen() {
    // Nobody else says that the textures are gone.
    for (ImTextureData* texture : ImGui::GetPlatformIO().Textures) {
      texture->SetTexID(ImTextureID_Invalid);
      texture->SetStatus(ImTextureStatus_Destroyed);
    }
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
  }
  Screen(const Screen&) = delete;
  Screen& operator=(const Screen&) = delete;

  // Returns the number of corners that a renderer would get.
  template <class Draw>
  int DrawFrame(Draw draw) {
    ImGui::GetIO().DeltaTime = 1.0F / 60;
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("test");
    draw();
    ImGui::End();
    ImGui::Render();
    return ImGui::GetDrawData()->TotalVtxCount;
  }
};

ViewedRun Simulate(const SimSetup& setup) {
  SimInput input = ReadScenario(std::string(SL_SOURCE_DIR "/") + kSetupScenario,
                                SettingsOf(setup));
  AddDrawnFaults(input);
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  ViewedRun run(input.config);
  const auto journal = JournalReader::Open(simulator.journal());
  for (std::size_t i = 0; journal && i < journal->size(); ++i)
    run.Add((*journal)[i]);
  run.Finish();
  return run;
}

// ImGui ends the program if, for example, a table is not closed.
TEST(Panels, DrawEveryMoment) {
  Screen screen;
  for (const Preset& preset : Presets()) {
    ViewedRun run = Simulate(preset.setup);
    Playback playback;
    SimSetup setup = preset.setup;
    playback.SetSpeed(100);
    playback.Play();
    while (!playback.is_paused()) {
      const int corners = screen.DrawFrame([&] {
        playback.Advance(0.0005, run.end());
        const ViewState state = run.StateAt(playback.now());
        EXPECT_FALSE(DrawSetup(setup));
        DrawTimeline(run, state, playback);
        ImGui::BeginChild("chain", ImVec2(900, 500));
        DrawChain(run.contracts(), state);
        ImGui::EndChild();
        ImGui::BeginChild("volatility", ImVec2(900, 200));
        DrawVolatility(run.contracts(), state);
        ImGui::EndChild();
        ImGui::BeginChild("budget", ImVec2(400, 200));
        DrawBudget(run.history(), state, playback.speed());
        ImGui::EndChild();
        DrawFeed(state);
        ImGui::BeginChild("results", ImVec2(400, 300));
        DrawResults(state);
        ImGui::EndChild();
      });
      EXPECT_GT(corners, 1'000);
    }
    EXPECT_EQ(playback.now(), 10 * kSecond);
  }
}

// The timeline of a run, and a mouse.
class Timeline {
 public:
  explicit Timeline(Playback& playback)
      : run_(Simulate({})), playback_(playback) {
    Draw();
  }

  // Moves to a share of the plot's width.
  void MoveInPlot(float share) {
    Move(plot_.x + share * (plot_end_.x - plot_.x),
         (plot_.y + plot_end_.y) / 2);
  }
  // The buttons are in the first line, 4.5 letters wide.
  void MoveToButton(int number) {
    Move(corner_.x + 10 +
             static_cast<float>(number) * (4.5F * ImGui::GetFontSize() + 8),
         corner_.y + 8);
  }
  void Press(bool is_down) {
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, is_down);
    Draw();
  }
  void Click() {
    Press(true);
    Press(false);
  }

 private:
  void Move(float x, float y) {
    ImGui::GetIO().AddMousePosEvent(x, y);
    Draw();
  }
  void Draw() {
    screen_.DrawFrame([&] {
      ImGui::BeginChild("timeline", ImVec2(1'000, 200));
      corner_ = ImGui::GetCursorScreenPos();
      DrawTimeline(run_, run_.StateAt(playback_.now()), playback_);
      plot_ = ImGui::GetItemRectMin();
      plot_end_ = ImGui::GetItemRectMax();
      ImGui::EndChild();
    });
  }

  Screen screen_;
  ViewedRun run_;
  Playback& playback_;
  ImVec2 corner_;
  ImVec2 plot_;
  ImVec2 plot_end_;
};

TEST(Panels, SeekWithTheMouse) {
  Playback playback;
  Timeline timeline(playback);
  timeline.MoveInPlot(0.9F);
  timeline.Click();
  EXPECT_GT(playback.now(), 8 * kSecond);
  EXPECT_LT(playback.now(), 10 * kSecond);
  timeline.MoveInPlot(0.5F);
  timeline.Press(true);
  EXPECT_GT(playback.now(), 4 * kSecond);
  EXPECT_LT(playback.now(), 6 * kSecond);
  timeline.MoveInPlot(1.2F);
  EXPECT_EQ(playback.now(), 10 * kSecond);
  timeline.MoveInPlot(-0.1F);
  EXPECT_EQ(playback.now(), 0);
  timeline.Press(false);
  timeline.MoveInPlot(0.5F);
  EXPECT_EQ(playback.now(), 0);
}

TEST(Panels, PlayAtTheEndStartsAgain) {
  Playback playback;
  Timeline timeline(playback);
  playback.Seek(10 * kSecond);
  timeline.MoveToButton(0);
  timeline.Click();
  EXPECT_EQ(playback.now(), 0);
  EXPECT_FALSE(playback.is_paused());
}

TEST(Panels, GoBackToTheLiveRun) {
  Playback playback(true);
  Timeline timeline(playback);
  playback.Seek(5 * kSecond);
  EXPECT_FALSE(playback.is_following());
  timeline.MoveToButton(1);
  timeline.Click();
  EXPECT_TRUE(playback.is_following());
}

TEST(Panels, DrawARunWithoutRecords) {
  Screen screen;
  ViewedRun run{SimConfig{}};
  Playback playback;
  screen.DrawFrame([&] {
    const ViewState state = run.StateAt(0);
    DrawTimeline(run, state, playback);
    DrawChain(run.contracts(), state);
    DrawVolatility(run.contracts(), state);
    DrawBudget(run.history(), state, playback.speed());
    DrawFeed(state);
    DrawResults(state);
  });
}

}  // namespace
}  // namespace strikeline
