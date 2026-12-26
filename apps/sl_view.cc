// Shows a run: of a journal, of a live run that still goes on, or of a
// simulation that the user sets up here. The page for browsers is this program
// too.

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <implot.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/html5.h>
#endif

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "apps/journal_files.h"
#include "apps/scenario.h"
#include "base/time.h"
#include "journal/journal.h"
#include "sim/maker_client.h"
#include "sim/simulator.h"
#include "view/panels.h"
#include "view/playback.h"
#include "view/setup.h"
#include "view/view_state.h"

#ifdef __EMSCRIPTEN__
EM_JS_DEPS(clipboard, "$UTF8ToString");
// Only pages from this machine or over HTTPS have a clipboard.
EM_JS(void, CopyInBrowser, (const char* text), {
  if (navigator.clipboard) navigator.clipboard.writeText(UTF8ToString(text));
});
#endif

namespace strikeline {
namespace {

constexpr std::string_view kUsage =
    R"(sl_view [JOURNAL [JOURNAL]]

Shows the run in the journal of a simulation, or in the two of a live run, those
of sl_world and sl_maker, also while they grow. Without a journal, it simulates
what you set up. Then the current directory must be that of the source code.
)";

// A simulation that has been run here.
struct Simulation {
  std::unique_ptr<ViewedRun> run;
  std::string hash;     // of the journal
  std::string command;  // that gives the same journal
};

Simulation Simulate(const SimSetup& setup) {
  const std::vector<std::string> settings = SettingsOf(setup);
  SimInput input = ReadScenario(kSetupScenario, settings);
  AddDrawnFaults(input);
  MakerClient client(input.config);
  Simulator simulator(input, client);
  simulator.Run();
  const auto journal = JournalReader::Open(simulator.journal());
  if (!journal) throw std::logic_error("the journal of the run is damaged");
  auto run = std::make_unique<ViewedRun>(input.config);
  for (std::size_t i = 0; i < journal->size(); ++i) run->Add((*journal)[i]);
  run->Finish();
  std::string command = std::string("sl_sim ") + kSetupScenario;
  for (const std::string& setting : settings) command += " --set " + setting;
  return {.run = std::move(run),
          .hash = std::to_string(HashJournal(simulator.journal())),
          .command = std::move(command)};
}

// What the window shows.
class Viewer {
 public:
  explicit Viewer(const std::vector<std::string>& journals) {
    if (!journals.empty()) {
      files_.emplace(journals);
      playback_ = Playback(files_->is_live());
    }
  }

  void Draw() {
    if (files_) {
      files_->Update(
          static_cast<TimeNs>(ImGui::GetTime() * static_cast<double>(kSecond)));
    } else if (must_simulate_) {
      StartSimulation();
    }
    ViewedRun* run = files_ ? &files_->run() : simulation_.run.get();
    if (run != nullptr) {
      playback_.Advance(static_cast<double>(ImGui::GetIO().DeltaTime),
                        run->end());
    }

    const ImGuiViewport* screen = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(screen->Pos);
    ImGui::SetNextWindowSize(screen->Size);
    ImGui::Begin("Strikeline", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    if (!files_) {
      ImGui::BeginChild("setup", ImVec2(18 * ImGui::GetFontSize(), 0));
      DrawSimulation();
      ImGui::EndChild();
      ImGui::SameLine();
    }
    ImGui::BeginChild("run");
    if (files_ && files_->left_out() > 0) {
      ImGui::Text("%lld records make no sense and are left out.",
                  static_cast<long long>(files_->left_out()));
    }
    if (run != nullptr) DrawRun(*run);
    ImGui::EndChild();
    ImGui::End();
  }

 private:
  void StartSimulation() {
    must_simulate_ = false;
    try {
      simulation_ = Simulate(setup_);
      error_.clear();
      playback_.Seek(0);
      playback_.Play();
    } catch (const UserError& error) {
      error_ = error.what();
    }
  }

  void DrawSimulation() {
    // The next frame begins with it.
    if (DrawSetup(setup_)) must_simulate_ = true;
    ImGui::Spacing();
    if (must_simulate_) ImGui::TextUnformatted("Running ...");
    if (!error_.empty()) ImGui::TextWrapped("Not possible: %s", error_.c_str());
    if (!simulation_.run) return;
    ImGui::TextWrapped("Hash of the journal: %s", simulation_.hash.c_str());
    ImGui::TextWrapped("The native program prints the same hash:");
    if (ImGui::Button("Copy its command"))
      ImGui::SetClipboardText(simulation_.command.c_str());
    if (ImGui::BeginItemTooltip()) {
      ImGui::PushTextWrapPos(30 * ImGui::GetFontSize());
      ImGui::TextUnformatted(simulation_.command.c_str());
      ImGui::PopTextWrapPos();
      ImGui::EndTooltip();
    }
  }

  void DrawRun(ViewedRun& run) {
    const ViewState state = run.StateAt(playback_.now());
    const auto begin = [](const char* name, float width, float height) {
      ImGui::BeginChild(name, ImVec2(width, height), ImGuiChildFlags_Borders);
    };
    const float line = ImGui::GetTextLineHeightWithSpacing();
    begin("timeline", 0, 9 * line);
    DrawTimeline(run, state, playback_);
    ImGui::EndChild();
    const ImVec2 rest = ImGui::GetContentRegionAvail();
    ImGui::BeginChild("left", ImVec2(rest.x * 0.68F, 0));
    begin("chain", 0, rest.y * 0.72F);
    DrawChain(run.contracts(), state);
    ImGui::EndChild();
    begin("volatility", 0, 0);
    DrawVolatility(run.contracts(), state);
    ImGui::EndChild();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("right");
    begin("budget", 0, rest.y * 0.3F);
    DrawBudget(run.history(), state, playback_.speed());
    ImGui::EndChild();
    begin("feed", 0, 4.5F * line);
    DrawFeed(state);
    ImGui::EndChild();
    begin("results", 0, 0);
    DrawResults(state);
    ImGui::EndChild();
    ImGui::EndChild();
  }

  std::optional<JournalFiles> files_;
  SimSetup setup_;
  Simulation simulation_;
  bool must_simulate_ = true;  // so that there is something to see at once
  std::string error_;
  Playback playback_;
};

class Window {
 public:
  static constexpr int kWidth = 1440;
  static constexpr int kHeight = 860;

  Window() {
    glfwSetErrorCallback([](int, const char* what) {
      std::fprintf(stderr, "window: %s\n", what);
    });
    if (glfwInit() == 0) throw std::runtime_error("no graphics");
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
#ifdef __EMSCRIPTEN__
    const char* const version = "#version 300 es";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
#else
    const char* const version = "#version 150";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
#endif
    window_ = glfwCreateWindow(kWidth, kHeight, "Strikeline", nullptr, nullptr);
    if (window_ == nullptr) throw std::runtime_error("no window");
    glfwMakeContextCurrent(window_);
    glfwSwapInterval(1);
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;  // no file for the layout
    ImGui::GetIO().Fonts->AddFontDefaultVector();
    ImGui_ImplGlfw_InitForOpenGL(window_, true);
#ifdef __EMSCRIPTEN__
    ImGui_ImplGlfw_InstallEmscriptenCallbacks(window_, "#canvas");
    // GLFW has no clipboard there.
    ImGui::GetPlatformIO().Platform_SetClipboardTextFn =
        [](ImGuiContext*, const char* text) { CopyInBrowser(text); };
#endif
    ImGui_ImplOpenGL3_Init(version);
    SetColors();
  }
  ~Window() {
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    glfwDestroyWindow(window_);
    glfwTerminate();
  }
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;

  [[nodiscard]] bool IsOpen() const {
    return glfwWindowShouldClose(window_) == 0;
  }

  void DrawFrame(Viewer& viewer) {
    glfwPollEvents();
    int width = 0;
    int height = 0;
    glfwGetWindowSize(window_, &width, &height);
#ifdef __EMSCRIPTEN__
    // The canvas fills this element of the page.
    double page_width = 0;
    double page_height = 0;
    emscripten_get_element_css_size("main", &page_width, &page_height);
    if (width != static_cast<int>(page_width) ||
        height != static_cast<int>(page_height)) {
      width = static_cast<int>(page_width);
      height = static_cast<int>(page_height);
      glfwSetWindowSize(window_, width, height);
    }
#endif
    // Everything grows with the window.
    ImGui::GetStyle().FontScaleMain =
        std::clamp(std::min(static_cast<float>(width) / kWidth,
                            static_cast<float>(height) / kHeight),
                   0.6F, 3.0F);
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    viewer.Draw();
    ImGui::Render();
    glfwGetFramebufferSize(window_, &width, &height);
    // GLFW's header brings that of OpenGL, whose name depends on the system.
    // NOLINTBEGIN(misc-include-cleaner)
    glViewport(0, 0, width, height);
    glClear(GL_COLOR_BUFFER_BIT);
    // NOLINTEND(misc-include-cleaner)
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(window_);
  }

 private:
  GLFWwindow* window_ = nullptr;
};

struct App {
  explicit App(const std::vector<std::string>& journals) : viewer(journals) {}
  Viewer viewer;  // first, because it can refuse the files
  Window window;
  void DrawFrame() { window.DrawFrame(viewer); }
};

void Main(std::span<char* const> arguments) {
  const std::vector<std::string> journals(arguments.begin(), arguments.end());
  for (const std::string& journal : journals)
    if (journal.starts_with("-")) throw UserError(std::string(kUsage));
  auto app = std::make_unique<App>(journals);
#ifdef __EMSCRIPTEN__
  // The browser calls this for each frame until the page closes.
  emscripten_set_main_loop_arg(
      [](void* data) { static_cast<App*>(data)->DrawFrame(); }, app.release(),
      0, false);
#else
  while (app->window.IsOpen()) app->DrawFrame();
#endif
}

}  // namespace
}  // namespace strikeline

int main(int argc, char** argv) {
  try {
    strikeline::Main(
        std::span(argv, static_cast<std::size_t>(argc)).subspan(1));
  } catch (const std::exception& error) {
    std::fputs(error.what(), stderr);
    std::fputs("\n", stderr);
    return 2;
  }
}
