#ifndef STRIKELINE_VIEW_PANELS_H_
#define STRIKELINE_VIEW_PANELS_H_

#include "pricing/contracts.h"
#include "view/playback.h"
#include "view/setup.h"
#include "view/view_state.h"

namespace strikeline {

// These draw into the current ImGui window. ImGui and ImPlot need a context.

void SetColors();

// The controls that decide which moment is shown.
void DrawTimeline(const ViewedRun& run, const ViewState& state,
                  Playback& playback);
// The quotes, with the strikes of each expiry in rows.
void DrawChain(const Contracts& contracts, const ViewState& state);
// Per expiry: the points and the curve of the last fit, and the hidden curve.
void DrawVolatility(const Contracts& contracts, const ViewState& state);
// The messages available until now, for about as long as the user has seen.
void DrawBudget(const History& history, const ViewState& state, double speed);
void DrawFeed(const ViewState& state);
void DrawResults(const ViewState& state);
// Returns whether the simulation must run: the user has pressed the button or
// chosen a preset.
[[nodiscard]] bool DrawSetup(SimSetup& setup);

}  // namespace strikeline

#endif  // STRIKELINE_VIEW_PANELS_H_
