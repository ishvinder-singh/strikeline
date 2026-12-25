"""Checks that each published latency result says where it comes from, and that its runs count.

  check_latency_results.py            checks results/latency*.json
  check_latency_results.py FILE...    checks these files
"""

import copy
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CONTEXT = ["commit", "config", "machine", "compiler", "flags", "cpu", "kernel", "network_card", "afxdp_mode",
           "isolated_cpus", "frequency_governor", "hyper_threading", "cpus", "order_entry"]  # fmt: skip
RUNS = 5
MESSAGES = 100_000
LATEST_SEND = 10_000  # nanoseconds, p99


def errors_in(result):
    context = result["context"]
    errors = [f"unknown {key}" for key in CONTEXT if context.get(key, "unknown") in ("unknown", "")]
    if context.get("machine") != "x86_64":
        errors.append("not measured on x86-64")
    if context.get("commit", "").endswith("-dirty"):
        errors.append("the source differed from the commit")
    if not context.get("flags", "unknown").startswith(("Release", "unknown")):
        errors.append("not a release build")
    if context.get("order_entry", "unknown") not in ("kernel TCP", "unknown"):
        errors.append("the orders did not go over the kernel's TCP")
    if len(result["runs"]) < RUNS:
        errors.append(f"fewer than {RUNS} runs")
    if result["protective_messages"] < MESSAGES:
        errors.append(f"fewer than {MESSAGES} messages")
    for number, run in enumerate(result["runs"], 1):
        if run["lateness"]["99"] > LATEST_SEND:
            errors.append(f"run {number}: the world sent too late")
        if any(value for losses in run["losses"].values() for value in losses.values()):
            errors.append(f"run {number}: something was lost")
        if set(run["losses"]) != {"world", "maker"}:
            errors.append(f"run {number}: a journal has no end")
        if run["reactions"] == 0:
            errors.append(f"run {number}: no reaction")
        if run["unprotected_moves"] > 0:
            errors.append(f"run {number}: moves without a reaction")
    return errors


def check_this_script():
    """A good result passes, and each fault is noticed."""
    nothing = {"records": 0, "packets_dropped": 0}
    run = {"lateness": {"99": 900}, "losses": {"world": nothing, "maker": nothing}}
    run |= {"reactions": 10_000, "unprotected_moves": 0}
    good = {
        "context": dict.fromkeys(CONTEXT, "known")
        | {"machine": "x86_64", "commit": "abc", "flags": "Release -O3", "order_entry": "kernel TCP"},
        "protective_messages": MESSAGES,
        "runs": [copy.deepcopy(run) for _ in range(RUNS)],
    }
    assert errors_in(good) == []

    def noticed(change):
        bad = copy.deepcopy(good)
        change(bad)
        assert len(errors_in(bad)) == 1, errors_in(bad)

    for key in CONTEXT[3:]:
        noticed(lambda bad, key=key: bad["context"].pop(key))
    noticed(lambda bad: bad["context"].update(machine="aarch64"))
    noticed(lambda bad: bad["context"].update(commit="abc-dirty"))
    noticed(lambda bad: bad["context"].update(flags="Debug -O0"))
    noticed(lambda bad: bad["context"].update(order_entry="AF_XDP"))
    noticed(lambda bad: bad["runs"].pop())
    noticed(lambda bad: bad["runs"][0].update(reactions=0))
    noticed(lambda bad: bad["runs"][4].update(unprotected_moves=1))
    noticed(lambda bad: bad.update(protective_messages=MESSAGES - 1))
    noticed(lambda bad: bad["runs"][2]["lateness"].update({"99": LATEST_SEND + 1}))
    noticed(lambda bad: bad["runs"][3]["losses"]["maker"].update(packets_dropped=1))


def main():
    check_this_script()
    files = [Path(name) for name in sys.argv[1:]] or sorted((ROOT / "results").glob("latency*.json"))
    failed = False
    for file in files:
        errors = errors_in(json.loads(file.read_text()))
        failed |= bool(errors)
        print(f"{file.name}: {'; '.join(errors) or 'ok'}")
    print(f"{len(files)} results checked")
    sys.exit(failed)


if __name__ == "__main__":
    main()
