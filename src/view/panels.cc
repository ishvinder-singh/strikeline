#include "view/panels.h"

#include <imgui.h>
#include <implot.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "feed/feed_handler.h"
#include "maker/hot_path.h"
#include "pricing/contracts.h"
#include "sim/results.h"
#include "view/playback.h"
#include "view/setup.h"
#include "view/view_state.h"

namespace strikeline {
namespace {

constexpr ImU32 kSurface = IM_COL32(0x19, 0x19, 0x19, 255);
constexpr ImU32 kText = IM_COL32(0xef, 0xef, 0xef, 255);
constexpr ImU32 kFaintText = IM_COL32(0x9c, 0x9c, 0x9c, 255);
// Three that can be told apart with red-green colour blindness.
constexpr ImU32 kBlue = IM_COL32(0x33, 0x8c, 0xed, 255);
constexpr ImU32 kOrange = IM_COL32(0xe7, 0x66, 0x24, 255);
constexpr ImU32 kAqua = IM_COL32(0x00, 0xa8, 0x88, 255);

struct Look {
  const char* name;
  const char* mark;
  ImU32 background;
  ImU32 text;
};

const Look& LookOf(QuoteState state) {
  // In the order of QuoteState.
  static constexpr std::array<Look, 5> kLooks = {{
      {"empty", "-", 0, kFaintText},
      {"fresh", "=", IM_COL32(0x0f, 0x4a, 0x96, 255), kText},
      {"stale", "!", kOrange, kSurface},
      {"being replaced", "~", kAqua, kSurface},
      {"just hit", "x", kText, kSurface},
  }};
  return kLooks[static_cast<std::size_t>(state)];
}

double Seconds(TimeNs time) {
  return static_cast<double>(time) / static_cast<double>(kSecond);
}

double IndexPoints(Price price) { return price.units() / 100.0; }

std::string NameOf(const Contracts& contracts, std::size_t expiry) {
  const double days = contracts.expiries()[expiry].years * 365;
  return std::to_string(std::lround(days)) + " days";
}

const char* NameOf(MakerState state) {
  static constexpr std::array<const char*, 7> kNames = {
      "stopped for good",
      "not logged on",
      "without a volatility",
      "blocked by the exchange's protection",
      "blind: the feed has a gap",
      "out: too few messages for new quotes",
      "quoting"};
  return kNames[static_cast<std::size_t>(state)];
}

const char* NameOf(FeedState state) {
  static constexpr std::array<const char*, 3> kNames = {"waiting", "in sync",
                                                        "gap"};
  return kNames[static_cast<std::size_t>(state)];
}

void Row(const char* name, double value, int digits, const char* unit) {
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::TextUnformatted(name);
  ImGui::TableNextColumn();
  ImGui::Text("%.*f %s", digits, value, unit);
}

// A small mark for each of these times, in one row of the timeline.
void PlotTimes(const char* name, const std::vector<TimeNs>& times, double row,
               ImU32 color) {
  const auto point = [](int index, void* data) {
    const auto& [list, y] =
        *static_cast<std::pair<const std::vector<TimeNs>*, double>*>(data);
    return ImPlotPoint(Seconds((*list)[static_cast<std::size_t>(index)]), y);
  };
  std::pair<const std::vector<TimeNs>*, double> data(&times, row);
  ImPlot::PlotScatterG(
      name, point, &data, static_cast<int>(times.size()),
      ImPlotSpec(ImPlotProp_Marker, ImPlotMarker_Square, ImPlotProp_MarkerSize,
                 2, ImPlotProp_LineColor, color));
}

void DrawOverview(const ViewedRun& run, Playback& playback) {
  const History& history = run.history();
  const double end = std::max(Seconds(run.end()), 1e-9);
  constexpr ImPlotFlags kPlain = ImPlotFlags_CanvasOnly | ImPlotFlags_NoFrame;
  if (!ImPlot::BeginPlot("##overview", ImVec2(-1, -1), kPlain)) return;
  static constexpr std::array<double, 4> kRows = {4, 3, 2, 1};
  static constexpr std::array<const char*, 4> kNames = {"moves", "gaps", "hits",
                                                        "Delete All"};
  ImPlot::SetupAxes("seconds", nullptr,
                    ImPlotAxisFlags_NoLabel | ImPlotAxisFlags_NoHighlight,
                    ImPlotAxisFlags_NoGridLines | ImPlotAxisFlags_NoHighlight);
  ImPlot::SetupAxesLimits(0, end, 0.5, 4.5, ImPlotCond_Always);
  ImPlot::SetupAxisTicks(ImAxis_Y1, kRows.data(),
                         static_cast<int>(kRows.size()), kNames.data());
  PlotTimes("moves", history.moves, kRows[0], kBlue);
  PlotTimes("gaps", history.gaps, kRows[1], kOrange);
  PlotTimes("hits", history.hits, kRows[2], kText);
  PlotTimes("Delete All", history.deletions, kRows[3], kAqua);
  const double now = Seconds(playback.now());
  ImPlot::PlotInfLines("now", &now, 1, ImPlotSpec(ImPlotProp_LineColor, kText));
  if (ImGui::IsItemActive()) {  // held, wherever the mouse is now
    const double chosen = std::clamp(ImPlot::GetPlotMousePos().x, 0.0, end);
    playback.Seek(static_cast<TimeNs>(chosen * static_cast<double>(kSecond)));
  }
  ImPlot::EndPlot();
}

void DrawSide(const ViewState::Quote& quote) {
  const Look& look = LookOf(quote.state);
  ImGui::TableNextColumn();
  if (look.background != 0)
    ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, look.background);
  ImGui::PushStyleColor(ImGuiCol_Text, look.text);
  if (quote.price == Price()) {
    ImGui::TextUnformatted(look.mark);
  } else {
    ImGui::Text("%s%7.2f", look.mark, IndexPoints(quote.price));
  }
  ImGui::PopStyleColor();
}

// A coloured square with its meaning.
void Key(const char* name, ImU32 color) {
  ImGui::SameLine(0, ImGui::GetFontSize());
  const float size = 0.7F * ImGui::GetFontSize();
  ImGui::ColorButton(
      name, ImGui::ColorConvertU32ToFloat4(color),
      ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
      ImVec2(size, size));
  ImGui::SameLine();
  ImGui::TextUnformatted(name);
}

void DrawLegend() {
  for (const QuoteState state :
       {QuoteState::kFresh, QuoteState::kStale, QuoteState::kReplacing,
        QuoteState::kHit, QuoteState::kEmpty}) {
    const Look& look = LookOf(state);
    ImGui::PushStyleColor(ImGuiCol_Button, look.background);
    ImGui::PushStyleColor(ImGuiCol_Text, look.text);
    ImGui::SmallButton(look.mark);
    ImGui::PopStyleColor(2);
    ImGui::SameLine();
    ImGui::TextUnformatted(look.name);
    ImGui::SameLine(0, 16);
  }
  ImGui::NewLine();
}

void DrawExpiry(const Contracts& contracts, const ViewState& state,
                std::size_t expiry, float width) {
  const double future = IndexPoints(state.future);
  const double years = contracts.expiries()[expiry].years;
  const ViewState::Expiry& fit = state.expiries[expiry];
  const std::string title = NameOf(contracts, expiry);
  if (!ImPlot::BeginPlot(title.c_str(), ImVec2(width, -1),
                         ImPlotFlags_NoInputs | ImPlotFlags_NoLegend))
    return;
  const double lowest = IndexPoints(contracts.lowest_strike(expiry));
  const double highest = IndexPoints(contracts.highest_strike(expiry));
  const double margin = 0.04 * (highest - lowest);
  ImPlot::SetupAxes(nullptr, nullptr, 0, ImPlotAxisFlags_AutoFit);
  ImPlot::SetupAxisLimits(ImAxis_X1, lowest - margin, highest + margin,
                          ImPlotCond_Always);
  ImPlot::SetupAxisTicks(ImAxis_X1, lowest, highest, 3);
  constexpr std::size_t kPoints = 41;
  const auto volatility = [years](double variance) {
    return 100 * std::sqrt(std::max(variance, 0.0) / years);
  };
  std::array<double, kPoints> strikes{};
  std::array<double, kPoints> hidden{};
  std::array<double, kPoints> fitted{};
  for (std::size_t i = 0; i < kPoints; ++i) {
    strikes[i] = lowest + (highest - lowest) * static_cast<double>(i) /
                              static_cast<double>(kPoints - 1);
    const double k = std::log(strikes[i] / future);
    hidden[i] = volatility(state.surface.Variance(expiry, years, k));
    if (fit.curve) fitted[i] = volatility(fit.curve->Variance(k));
  }
  constexpr int kCount = static_cast<int>(kPoints);
  ImPlot::PlotLine(
      "hidden", strikes.data(), hidden.data(), kCount,
      ImPlotSpec(ImPlotProp_LineColor, kFaintText, ImPlotProp_LineWeight, 4));
  if (fit.curve) {
    ImPlot::PlotLine(
        "fitted", strikes.data(), fitted.data(), kCount,
        ImPlotSpec(ImPlotProp_LineColor, kBlue, ImPlotProp_LineWeight, 2));
  }
  std::vector<double> xs;
  std::vector<double> ys;
  for (const auto& [k, variance] : fit.points) {
    xs.push_back(future * std::exp(k));
    ys.push_back(volatility(variance));
  }
  ImPlot::PlotScatter(
      "market", xs.data(), ys.data(), static_cast<int>(xs.size()),
      ImPlotSpec(ImPlotProp_Marker, ImPlotMarker_Circle, ImPlotProp_MarkerSize,
                 3, ImPlotProp_LineColor, kOrange));
  ImPlot::EndPlot();
}

// How often the episodes had which length.
void DrawTimesToSafe(const std::vector<TimeNs>& episodes) {
  // Four bars for each power of ten, from 1 us to 10 s.
  constexpr int kBarsPerPower = 4;
  constexpr int kBars = 7 * kBarsPerPower;
  std::array<double, kBars> powers{};  // of ten, in the middle of each bar
  std::array<double, kBars> counts{};
  for (std::size_t i = 0; i < powers.size(); ++i)
    powers[i] = (static_cast<double>(i) + 0.5) / kBarsPerPower;
  for (const TimeNs length : episodes) {
    const double power =
        std::log10(static_cast<double>(std::max(length, kMicrosecond)) /
                   static_cast<double>(kMicrosecond));
    const int bar =
        std::min(static_cast<int>(power * kBarsPerPower), kBars - 1);
    ++counts[static_cast<std::size_t>(bar)];
  }
  if (!ImPlot::BeginPlot("Time to safe", ImVec2(-1, -1),
                         ImPlotFlags_NoInputs | ImPlotFlags_NoLegend))
    return;
  static constexpr std::array<const char*, 7> kNames = {
      "1 us", "10 us", "100 us", "1 ms", "10 ms", "100 ms", "1 s"};
  ImPlot::SetupAxes(nullptr, "episodes", 0, ImPlotAxisFlags_AutoFit);
  ImPlot::SetupAxisLimits(ImAxis_X1, 0, 7, ImPlotCond_Always);
  ImPlot::SetupAxisTicks(ImAxis_X1, 0, 6, 7, kNames.data());
  ImPlot::PlotBars(
      "episodes", powers.data(), counts.data(), kBars, 0.9 / kBarsPerPower,
      ImPlotSpec(ImPlotProp_FillColor, kBlue, ImPlotProp_LineColor, kBlue));
  ImPlot::EndPlot();
}

void Choose(const char* name, const char*& value,
            std::initializer_list<const char*> choices) {
  if (!ImGui::BeginCombo(name, value)) return;
  for (const char* choice : choices) {
    if (ImGui::Selectable(choice, std::string_view(value) == choice))
      value = choice;
  }
  ImGui::EndCombo();
}

}  // namespace

void SetColors() {
  ImGui::StyleColorsDark();
  ImPlot::StyleColorsDark();
  ImPlot::GetStyle().PlotMinSize = ImVec2(100, 50);
  ImPlot::GetStyle().FitPadding = ImVec2(0, 0.1F);
  ImGuiStyle& style = ImGui::GetStyle();
  style.WindowPadding = ImVec2(10, 8);
  style.CellPadding = ImVec2(4, 1);
  style.Colors[ImGuiCol_WindowBg] = ImGui::ColorConvertU32ToFloat4(kSurface);
  style.Colors[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(kText);
  style.Colors[ImGuiCol_FrameBg] =
      ImGui::ColorConvertU32ToFloat4(IM_COL32(0x38, 0x38, 0x38, 255));
}

void DrawTimeline(const ViewedRun& run, const ViewState& state,
                  Playback& playback) {
  const ImVec2 size(4.5F * ImGui::GetFontSize(), 0);
  if (ImGui::Button(playback.is_paused() ? "Play" : "Pause", size)) {
    if (playback.is_paused()) {
      const bool is_at_end = playback.now() >= run.end();
      if (is_at_end && !playback.is_live()) playback.Seek(0);
      playback.Play();
    } else {
      playback.Pause();
    }
  }
  if (playback.is_live()) {
    ImGui::SameLine();
    ImGui::BeginDisabled(playback.is_following());
    if (ImGui::Button("Live", size)) playback.Follow();
    ImGui::EndDisabled();
  }
  ImGui::SameLine();
  double speed = playback.speed();
  ImGui::SetNextItemWidth(14 * ImGui::GetFontSize());
  if (ImGui::SliderScalar("speed", ImGuiDataType_Double, &speed,
                          &Playback::kSlowest, &Playback::kFastest, "%.4gx",
                          ImGuiSliderFlags_Logarithmic))
    playback.SetSpeed(speed);
  const History& history = run.history();
  ImGui::SameLine(0, 20);
  ImGui::TextUnformatted("Next:");
  const auto jump = [&](const char* name, const std::vector<TimeNs>& times) {
    ImGui::SameLine();
    ImGui::BeginDisabled(times.empty() || times.back() <= playback.now());
    if (ImGui::Button(name)) playback.JumpToNext(times);
    ImGui::EndDisabled();
  };
  jump("move", history.moves);
  jump("gap", history.gaps);
  jump("hit", history.hits);
  jump("Delete All", history.deletions);
  ImGui::SameLine(0, 20);
  ImGui::Text("%.6f s   Future %.2f   Market maker: %s",
              Seconds(playback.now()), IndexPoints(state.future),
              NameOf(state.maker));
  DrawOverview(run, playback);
}

void DrawChain(const Contracts& contracts, const ViewState& state) {
  DrawLegend();
  const std::size_t expiries = contracts.expiries().size();
  const std::size_t rows = contracts.option_count() / expiries / 2;
  constexpr int kColumns = 5;
  ImGui::PushFont(nullptr, 0.8F * ImGui::GetStyle().FontSizeBase);
  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(2, 1));
  if (ImGui::BeginTable("chain", kColumns * static_cast<int>(expiries),
                        ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_SizingFixedFit)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    for (std::size_t expiry = 0; expiry < expiries; ++expiry) {
      ImGui::TableSetupColumn(NameOf(contracts, expiry).c_str(), 0,
                              ImGui::CalcTextSize("180 days").x);
      for (const char* name : {"call bid", "call ask", "put bid", "put ask"})
        ImGui::TableSetupColumn(name, 0, ImGui::CalcTextSize("=1234.50").x);
    }
    ImGui::TableHeadersRow();
    // The highest strike first.
    for (std::size_t row = rows; row-- > 0;) {
      ImGui::TableNextRow();
      for (std::size_t expiry = 0; expiry < expiries; ++expiry) {
        const std::size_t call = 2 * (expiry * rows + row);
        ImGui::TableNextColumn();
        ImGui::Text(
            "%.0f",
            IndexPoints(
                contracts.option(static_cast<InstrumentId>(call + 1)).strike));
        for (const std::size_t option : {call, call + 1}) {
          for (const ViewState::Quote& quote : state.quotes[option])
            DrawSide(quote);
        }
      }
    }
    ImGui::EndTable();
  }
  ImGui::PopStyleVar();
  ImGui::PopFont();
}

void DrawVolatility(const Contracts& contracts, const ViewState& state) {
  ImGui::TextUnformatted("Volatility in % by strike:");
  Key("hidden", kFaintText);
  Key("fitted", kBlue);
  Key("from the market's prices", kOrange);
  const std::size_t expiries = contracts.expiries().size();
  const float width =
      ImGui::GetContentRegionAvail().x / static_cast<float>(expiries) - 6;
  for (std::size_t expiry = 0; expiry < expiries; ++expiry) {
    if (expiry > 0) ImGui::SameLine();
    DrawExpiry(contracts, state, expiry, width);
  }
}

void DrawBudget(const History& history, const ViewState& state, double speed) {
  constexpr double kSecondsSeen = 5;
  const double now = Seconds(state.time);
  const double start = now - kSecondsSeen * speed;
  // From the last change before the start on.
  const auto begin =
      std::upper_bound(history.budget.begin(), history.budget.end(), start,
                       [](double time, const History::Budget& budget) {
                         return time < Seconds(budget.time);
                       });
  std::vector<double> times;
  std::vector<double> available;
  for (auto step = begin == history.budget.begin() ? begin : begin - 1;
       step != history.budget.end() && step->time <= state.time; ++step) {
    times.push_back(Seconds(step->time) - now);
    available.push_back(step->available);
  }
  times.push_back(0);
  available.push_back(state.available);
  std::vector<double> deletions;
  for (const TimeNs time : history.deletions) {
    if (time <= state.time && Seconds(time) >= start)
      deletions.push_back(Seconds(time) - now);
  }

  if (!ImPlot::BeginPlot("Messages available", ImVec2(-1, -1),
                         ImPlotFlags_NoInputs))
    return;
  ImPlot::SetupAxes("seconds before now", nullptr, 0, 0);
  ImPlot::SetupAxisLimits(ImAxis_X1, start - now, 0, ImPlotCond_Always);
  const double limit = history.budget.front().available;
  ImPlot::SetupAxisLimits(ImAxis_Y1, 0, limit * 1.1, ImPlotCond_Always);
  ImPlot::SetupLegend(ImPlotLocation_NorthWest);
  ImPlot::PlotStairs(
      "available", times.data(), available.data(),
      static_cast<int>(times.size()),
      ImPlotSpec(ImPlotProp_LineColor, kBlue, ImPlotProp_LineWeight, 2));
  ImPlot::PlotInfLines("Delete All", deletions.data(),
                       static_cast<int>(deletions.size()),
                       ImPlotSpec(ImPlotProp_LineColor, kAqua));
  ImPlot::EndPlot();
}

void DrawFeed(const ViewState& state) {
  if (!ImGui::BeginTable(
          "feed", 5,
          ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp))
    return;
  for (const char* name : {"feed", "state", "gaps", "first on A", "first on B"})
    ImGui::TableSetupColumn(name);
  ImGui::TableHeadersRow();
  static constexpr std::array<const char*, 2> kNames = {"future", "options"};
  for (std::size_t i = 0; i < state.feeds.size(); ++i) {
    const ViewState::Feed& feed = state.feeds[i];
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(kNames[i]);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(NameOf(feed.state));
    for (const std::int64_t count :
         {feed.gaps, feed.first_arrivals[0], feed.first_arrivals[1]}) {
      ImGui::TableNextColumn();
      ImGui::Text("%lld", static_cast<long long>(count));
    }
  }
  ImGui::EndTable();
}

void DrawResults(const ViewState& state) {
  const MakerResults& results = state.results;
  const double seconds = std::max(Seconds(results.duration), 1e-9);
  const double all_time = std::max(
      Seconds(results.duration) * static_cast<double>(results.sides), 1e-9);
  if (ImGui::BeginTable(
          "results", 2,
          ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
    Row("Captured edge", results.ordinary_edge / seconds, 0, "price units/s");
    Row("Pick-off loss", 0 - results.sniper_edge / seconds, 0, "price units/s");
    Row("Live share of the quotes", 100 * Seconds(results.live_time) / all_time,
        1, "%");
    Row("Live and not stale", 100 * Seconds(results.good_live_time) / all_time,
        1, "%");
    Row("Time to safe, median",
        1e3 * Seconds(EpisodeQuantile(results.episodes, 50)), 3, "ms");
    Row("Time to safe, 99th percentile",
        1e3 * Seconds(EpisodeQuantile(results.episodes, 99)), 3, "ms");
    ImGui::EndTable();
  }
  DrawTimesToSafe(results.episodes);
}

bool DrawSetup(SimSetup& setup) {
  static std::size_t chosen = 0;
  bool must_run = false;
  for (std::size_t i = 0; i < Presets().size(); ++i) {
    if (ImGui::RadioButton(Presets()[i].name, chosen == i)) {
      chosen = i;
      setup = Presets()[i].setup;
      must_run = true;
    }
  }
  ImGui::Spacing();
  ImGui::TextWrapped("%s", Presets()[chosen].what_to_look_for);
  ImGui::Separator();
  ImGui::PushItemWidth(9.5F * ImGui::GetFontSize());
  ImGui::InputInt("seed", &setup.seed);
  Choose("policy", setup.policy,
         {"batch", "worst_first", "delete_requote", "reserve_delete",
          "cost_based"});
  ImGui::InputInt("messages/s", &setup.message_limit);
  ImGui::InputInt("sniper, us", &setup.sniper_latency);
  ImGui::InputInt("sniper msgs/s", &setup.sniper_limit, 10);
  ImGui::InputInt("deferral, us", &setup.deferral, 10);
  Choose("faults", setup.profile, {"calm", "lossy", "hostile"});
  ImGui::PopItemWidth();
  if (ImGui::Button("Run 10 s", ImVec2(-1, 0))) must_run = true;
  return must_run;
}

}  // namespace strikeline
