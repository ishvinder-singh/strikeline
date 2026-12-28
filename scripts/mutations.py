"""Plants known bugs, one at a time, and checks that the test that should find each of them fails.

  mutations.py COMPILER [NAME...]

COMPILER is a Clang with libFuzzer. The bugs are planted in a copy of the source code under build/mutations.
"""

import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WORK = ROOT / "build" / "mutations"
SOURCE = WORK / "source"
BUILD = WORK / "build"


@dataclass(frozen=True)
class Mutation:
    file: str
    old: str
    new: str
    target: str
    # Arguments of the test program. It must fail with the bug and pass without it.
    arguments: tuple[str, ...]


def gtest(program, name):
    return f"tests/{program}", (f"--gtest_filter={name}",)


def simulate(scenario):
    """Runs in the source directory of the copy. CTest uses the same seeds."""
    return "tests/dst", (f"scenarios/{scenario}.ini", "hostile", "1-30")


def fuzz(name):
    return f"fuzz/fuzz_{name}", ("-max_total_time=20", f"-artifact_prefix={WORK}/", str(SOURCE / "fuzz/seeds" / name))


MUTATIONS = {
    "quote_keeps_priority_when_quantity_rises": Mutation(
        "src/exchange/matching.cc",
        "return old.price == price && qty <= old.qty;",
        "return old.price == price;",
        *gtest("exchange_test", "ExchangeVsReference.*"),
    ),
    "message_window_is_one_too_wide": Mutation(
        "src/exchange/exchange.cc",
        "window(configuration.message_limit,",
        "window(configuration.message_limit + (configuration.message_limit > 0 ? 1U : 0U),",
        *gtest("exchange_test", "Exchange.ThrottleIsASlidingWindow"),
    ),
    "deferred_order_is_deferred_again": Mutation(
        "src/exchange/exchange.cc",
        "  EnterOrder(now, deferred.participant, deferred.request_seq, deferred.order);",
        "  OnNewOrder(now, deferred.participant, deferred.request_seq, deferred.order);",
        *gtest("exchange_test", "Exchange.DefersAggressiveOrdersOnce"),
    ),
    "feed_handler_installs_an_old_snapshot": Mutation(
        "src/feed/feed_handler.cc",
        "if (next_seq < next_seq_) return {};",
        "",
        *gtest("feed_test", "FeedHandler.RecoversFromSnapshot"),
    ),
    "heartbeat_does_not_reveal_a_lost_packet": Mutation(
        "src/feed/feed_handler.cc",
        "if (header.seq >= next_seq_) state_ = FeedState::kGap;",
        "if (header.seq > next_seq_) state_ = FeedState::kGap;",
        *gtest("feed_test", "FeedHandler.ArbitratesTwoLines"),
    ),
    "feed_decoder_does_not_check_an_index": Mutation(
        "src/protocol/feed_decoder.cc",
        "start.other > IndexOf(Side::kAsk)",
        "start.other > IndexOf(Side::kAsk) + 1",
        *fuzz("feed_packet"),
    ),
    "throttled_quote_counts_as_deleted": Mutation(
        "src/maker/order_state.cc",
        "  if (answered == MessageType::kNewOrder) hedge_ = {};\n  Forget();\n  return answered;",
        "  if (answered == MessageType::kNewOrder) hedge_ = {};\n  Forget();\n"
        "  for (QuoteSide& side : sides_) side.acknowledged = {};\n  return answered;",
        *simulate("stress"),
    ),
    "worst_case_ignores_changes_in_flight": Mutation(
        "src/maker/order_state.cc",
        "  for (std::size_t i = 0; i < s.change_count; ++i)\n    qty += s.changes[i].quote.qty;\n  return positions_",
        "  return positions_",
        *simulate("stress"),
    ),
    "resent_fill_counts_twice": Mutation(
        "src/maker/order_state.cc",
        "  if (is_resent) return was_missing;",
        "  if (is_resent) positions_[message.instrument] *= 2;\n  if (is_resent) return was_missing;",
        *simulate("stress"),
    ),
    "hedge_uses_the_reserved_message": Mutation(
        "src/maker/hot_path.h",
        "  if (budget_.Available(now) < 2) {",
        "  if (budget_.Available(now) < 1) {",
        *simulate("stress"),
    ),
    "quotes_before_all_missed_fills": Mutation(
        "src/maker/hot_path.h",
        "is_logged_on_ && !is_closing_ && orders_.position_is_certain() &&",
        "is_logged_on_ && !is_closing_ &&",
        *simulate("stress"),
    ),
    "policy_runs_while_the_feed_is_blind": Mutation(
        "src/maker/hot_path.h",
        "if (state() == MakerState::kQuoting && SeesMarket()) RunPolicy(now, sink);",
        "if (state() == MakerState::kQuoting) RunPolicy(now, sink);",
        *gtest("maker_test", "Quoter.PullsQuotesAfterGrace"),
    ),
    "crossing_quote_is_sent_again_at_once": Mutation(
        "src/maker/hot_path.cc",
        "    quoter_.OnRejected(now, side);",
        "    static_cast<void>(side);",
        *gtest("maker_test", "Quoter.WaitsAfterTheExchangeRejectsASide"),
    ),
    "repeated_deletion_is_dropped_when_sight_returns": Mutation(
        "src/maker/hot_path.cc",
        "  blindness_is_done_ = false;\n  has_sight_ = true;",
        "  blindness_is_done_ = false;\n  delete_again_at_ = kNever;\n  has_sight_ = true;",
        *gtest("maker_test", "Budget.DeleteAllIsRepeated"),
    ),
    "fit_includes_own_quotes": Mutation(
        "src/maker/fit_inputs.cc",
        "    if (own.Find(order.id)) return;",
        "    static_cast<void>(own);",
        *gtest("maker_test", "FitPath.IgnoresOwnQuotes"),
    ),
    "fit_path_does_not_learn_of_own_orders": Mutation(
        "src/sim/maker_client.cc",
        "    fit_path_.OnOwnOrders(orders);",
        "    static_cast<void>(orders);",
        *simulate("stress"),
    ),
    "fit_skips_the_butterfly_check": Mutation(
        "src/maker/fit_path.cc",
        "  if (!HasNoButterflyArbitrage(curve, low, high))\n    return FitOutcome::kButterflyArbitrage;\n",
        "",
        *gtest("maker_test", "Svi.RejectsArbitrage"),
    ),
}


def build(mutations):
    targets = {Path(mutation.target).name for mutation in mutations}
    subprocess.run(["cmake", "--build", BUILD, "--target", *targets], check=True, stdout=subprocess.DEVNULL)


def test_passes(mutation):
    return subprocess.run([BUILD / mutation.target, *mutation.arguments], cwd=SOURCE, capture_output=True).returncode == 0


def main():
    compiler, names = sys.argv[1], sys.argv[2:] or list(MUTATIONS)
    shutil.rmtree(SOURCE, ignore_errors=True)
    SOURCE.mkdir(parents=True)
    for part in ("CMakeLists.txt", "CMakePresets.json"):
        shutil.copy2(ROOT / part, SOURCE)
    for part in ("apps", "cmake", "docs", "fuzz", "scenarios", "scripts", "src", "tests"):
        # New timestamps: the build must not keep objects with the bug of an earlier run.
        shutil.copytree(ROOT / part, SOURCE / part, copy_function=shutil.copyfile)
    # A bug may cause a warning, such as an unused parameter, but it must compile.
    options = [f"-DCMAKE_CXX_COMPILER={compiler}", "-DCMAKE_CXX_FLAGS=-w"]
    configure = ["cmake", "-S", SOURCE, "-B", BUILD, "--preset", "fuzz", *options]
    subprocess.run(configure, check=True, stdout=subprocess.DEVNULL)

    chosen = [MUTATIONS[name] for name in names]
    build(chosen)
    # Several bugs can share a test. One after another, because some tests use all processors.
    for mutation in {(m.target, m.arguments): m for m in chosen}.values():
        if not test_passes(mutation):
            sys.exit(f"{mutation.target} {' '.join(mutation.arguments)} fails without a bug")

    missed = 0
    for name, mutation in zip(names, chosen):
        path = SOURCE / mutation.file
        original = path.read_text()
        if original.count(mutation.old) != 1:
            sys.exit(f"{name}: the text to replace is not in {mutation.file} exactly once")
        path.write_text(original.replace(mutation.old, mutation.new))
        build([mutation])
        found = not test_passes(mutation)
        path.write_text(original)
        print(f"{name}: {'found' if found else 'NOT FOUND'}", flush=True)
        missed += not found
    sys.exit(missed > 0)


if __name__ == "__main__":
    main()
