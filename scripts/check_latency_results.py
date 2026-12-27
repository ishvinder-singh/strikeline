"""Checks that each published latency result says where it comes from, and that its runs count.

  check_latency_results.py            checks results/latency*.json and results/xp3.json
  check_latency_results.py FILE...    checks these files
"""

import configparser
import copy
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "analysis"))
from results import parse_time  # noqa: E402

CONTEXT = ["commit", "config", "machine", "compiler", "flags", "sanitizer", "cpu", "kernel", "network_card",
           "afxdp_mode", "isolated_cpus", "frequency_governor", "hyper_threading", "cpus", "order_entry"]  # fmt: skip
# What makes the results of scenarios/latency.ini comparable.
SETTINGS = {"world.quoters": "0", "world.snipers": "0", "exchange.throttle_limit": "100000",
            "maker.vol_source": "true", "maker.policy": "worst_first"}  # fmt: skip
REACTIONS = 400  # per second. The future moves 500 times, but the market maker starts late and ends early.
RUNS = 5
MESSAGES = 100_000
LATEST_SEND = 10_000  # nanoseconds, p99


def errors_in(result):
    context = result["context"]
    config = configparser.ConfigParser()
    config.read_string(context["config"])
    seconds = parse_time(config["world"]["duration"]) / 1e9
    errors = [f"unknown {key}" for key in CONTEXT if context.get(key, "unknown") in ("unknown", "")]
    if context.get("machine") != "x86_64":
        errors.append("not measured on x86-64")
    if context.get("commit", "").endswith("-dirty"):
        errors.append("the source differed from the commit")
    for name, expected in SETTINGS.items():
        section, key = name.split(".")
        if config[section][key] != expected:
            errors.append(f"{name} is not {expected}")
    flags = context.get("flags", "unknown")
    if flags != "unknown" and ("unknown" in flags or not flags.startswith("Release")):
        errors.append("not a release build")
    if context.get("sanitizer", "unknown") not in ("none", "unknown"):
        errors.append("built with a sanitizer")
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
        if run["reactions"] < REACTIONS * seconds:
            errors.append(f"run {number}: fewer than {REACTIONS} reactions per second")
        if run["unprotected_moves"] > 0:
            errors.append(f"run {number}: moves without a reaction")
        if run["unprotected_moves"] < 0:
            errors.append(f"run {number}: reactions without a move")
    return errors


def errors_in_experiment_3(results):
    """Its runs may be late if the totals leave them out, and on the busy machine, moves may have no reaction."""
    errors = []
    for result in results:
        allowed = ["the world sent too late"] + ["moves without a reaction"] * (result["machine"] == "busy")
        found = [error for error in errors_in(result) if not error.endswith(tuple(allowed))]
        counting = [run for run in result["runs"] if run["lateness"]["99"] <= LATEST_SEND]
        if result["protective_messages"] != sum(run["protective_messages"] for run in counting):
            found.append("the totals contain a run that does not count")
        errors += [f"{result['machine']}, {result['receiver']}: {error}" for error in found]
    return errors


def check_this_script():
    """A good result passes, and each fault is noticed."""
    nothing = {"records": 0, "packets_dropped": 0}
    run = {"lateness": {"99": 900}, "losses": {"world": nothing, "maker": nothing}}
    run |= {"reactions": 20_000, "unprotected_moves": 0}
    config = (
        "[world]\nduration = 42s\nquoters = 0\nsnipers = 0\n[exchange]\nthrottle_limit = 100000\n"
        "[maker]\nvol_source = true\npolicy = worst_first\n"
    )
    good = {
        "context": dict.fromkeys(CONTEXT, "known")
        | {"machine": "x86_64", "commit": "abc", "flags": "Release -O3", "order_entry": "kernel TCP"}
        | {"config": config, "sanitizer": "none"},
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
    noticed(lambda bad: bad["context"].update(flags="unknown -O0 unknown"))
    noticed(lambda bad: bad["context"].update(sanitizer="address"))
    for old, new in (("quoters = 0", "quoters = 2"), ("= 100000", "= 25"), ("worst_first", "batch")):
        noticed(lambda bad, old=old, new=new: bad["context"].update(config=config.replace(old, new)))
    noticed(lambda bad: bad["context"].update(order_entry="AF_XDP"))
    noticed(lambda bad: bad["runs"].pop())
    noticed(lambda bad: bad["runs"][0].update(reactions=42 * REACTIONS - 1))
    noticed(lambda bad: bad["runs"][4].update(unprotected_moves=1))
    noticed(lambda bad: bad["runs"][4].update(unprotected_moves=-1))
    noticed(lambda bad: bad.update(protective_messages=MESSAGES - 1))
    noticed(lambda bad: bad["runs"][2]["lateness"].update({"99": LATEST_SEND + 1}))
    noticed(lambda bad: bad["runs"][3]["losses"]["maker"].update(packets_dropped=1))

    busy = copy.deepcopy(good) | {"machine": "busy", "receiver": "kernel"}
    for run in busy["runs"]:
        run.update(protective_messages=MESSAGES // 4, unprotected_moves=1)
    busy["runs"][0]["lateness"]["99"] = LATEST_SEND + 1
    assert errors_in_experiment_3([busy]) == []
    quiet = busy | {"machine": "quiet"}
    assert len(errors_in_experiment_3([busy, quiet])) == RUNS
    assert len(errors_in_experiment_3([busy | {"protective_messages": 2 * MESSAGES}])) == 1
    assert len(errors_in_experiment_3([busy | {"context": good["context"] | {"cpu": "unknown"}}])) == 1


def main():
    check_this_script()
    published = [*sorted((ROOT / "results").glob("latency*.json")), ROOT / "results/xp3.json"]
    files = [Path(name) for name in sys.argv[1:]] or published
    failed = False
    for file in files:
        result = json.loads(file.read_text())
        errors = errors_in_experiment_3(result) if isinstance(result, list) else errors_in(result)
        failed |= bool(errors)
        print(f"{file.name}: {'; '.join(errors) or 'ok'}")
    print(f"{len(files)} results checked")
    sys.exit(failed)


if __name__ == "__main__":
    main()
