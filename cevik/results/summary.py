#!/usr/bin/env python3
"""Compute the results that appear only in the text of the paper from raw measurements.

summary.py [--data DIR]     DIR holds the CSV files; the default is the directory of this script
"""
import argparse
import os
import random
import statistics

import paper
from paper import BASE, CHAIN, FULL, ORDERS, Experiment, gmean, idle, idle_shares, rows, table

D = CHAIN[4]
RET = "baseline+ABCD/early_return"
BEFORE_E = [("C, D", D, FULL), ("C", CHAIN[3], "baseline+ABCE"), ("D", "baseline+ABD", "baseline+ABDE"), ("none", CHAIN[2], "baseline+ABE")]  # steps before E, without and with E


def section(name, title):
    print(f"\n{title} (Section {name})")


def show(e, lines):
    table(["", "speedup", "95% interval", "range over traces"], [[title, e.speedup(a, b), e.interval(a, b), e.span(a, b)] for title, a, b in lines])


def idle_time():
    section("3", "Idle updates in the tuned baseline")
    v = {b: idle(b) for b in CHAIN}
    base = v[BASE].values()
    for i, title in enumerate(("% of the updates", "% of the run time")):
        x = [100 * t[i] for t in base]
        print(f"  {title}: {statistics.mean(x):.0f} (from {min(x):.0f} to {max(x):.0f})")
    for title, f in (("without idle updates", lambda t: 1 / (1 - t[1])), ("also without the rest of the cycles in which no unit makes progress", lambda t: 1 / (1 - t[1] - t[2]))):
        x = [f(t) for t in base]
        print(f"  bound of the speedup {title}: {gmean(x):.2f} ({min(x):.2f}-{max(x):.2f})")
    section("7.2", "Idle updates after each step")
    updates = {b: {} for b in CHAIN}
    cost = {b: {} for b in CHAIN}
    for r in rows("idle_updates.csv"):
        x = {k: float(y) for k, y in r.items() if k not in ("trace", "binary")}
        updates[r["binary"]].setdefault(r["trace"], []).append(x["updates"])
        cost[r["binary"]].setdefault(r["trace"], []).append(x["ticks_in_idle_updates"] / x["idle_updates"] - x["ticks_per_counter_read"])
    cost = {b: statistics.mean(statistics.median(x) for x in c.values()) for b, c in cost.items()}
    table(["version", "% of updates", "% of run time", "bound", "updates carried out (%)", "cost of one idle update"],
          [[b, f"{100 * statistics.mean(t[0] for t in v[b].values()):.0f}", f"{100 * statistics.mean(t[1] for t in v[b].values()):.0f}", gmean(1 / (1 - t[1] - t[2]) for t in v[b].values()),
            f"{100 * statistics.mean(statistics.median(updates[b][t]) / statistics.median(updates[BASE][t]) for t in updates[b]):.0f}", cost[b] / cost[BASE]] for b in CHAIN])
    e = Experiment("steps_one_config")
    after = {paper.short(t): t for t in e.traces}
    mean = {b: statistics.mean(e.time[b, t] / e.time[BASE, t] for t in e.traces) for b in CHAIN}
    bound = statistics.mean(e.time[D, after[t]] * (1 - x[1] - x[2]) / e.time[BASE, after[t]] for t, x in v[D].items())
    print(f"  at the bound, sleeping would give {100 * (mean[D] - bound) / (1 - bound):.0f}% of the saved time, and steps C and D {100 * (mean[CHAIN[2]] - mean[D]) / (1 - bound):.0f}%")


def release():
    section("7.1", "Release 2026-04")
    show(Experiment("release_2026_04"), [("original / release, default build", "original_O3", "release_O3"), ("original / release, optimized build", "original", "release"),
                                         ("Cevik against the release, default build", "release_O3", FULL), ("Cevik against the release, optimized build", "release", FULL)])


def ladder():
    section("7.1", "From the original")
    show(Experiment("from_original"), [("contiguous queues in the baseline", "baseline_std_containers", BASE), ("optimized build of the original", "original_O3", "original"),
                                       ("baseline against the original, same build", "original", BASE), ("Cevik against the original, same build", "original", FULL),
                                       ("Cevik against the original, default builds", "original_O3", "cevik_O3"), ("Cevik against the original as distributed", "original_O3", FULL)])


def steps():
    section("7.2", "All steps, and step E after step D with early returns")
    for name in ("steps_sweep", "steps_one_config"):
        e = Experiment(name)
        print(" ", name)
        show(e, [("all steps", BASE, FULL), ("steps A to D", BASE, D), ("early returns added to step D", D, RET), ("step E after this version", RET, FULL)])
        shares = [100 * (e.time[D, t] - e.time[FULL, t]) / (e.time[BASE, t] - e.time[FULL, t]) for t in e.traces]
        print(f"  step E gives {min(shares):.0f}% to {max(shares):.0f}% of the saved time of a trace")
    section("7.2", "One change undone")
    show(Experiment("variants"), [("tag array", "cevik/no_tag_array", FULL), ("bitmaps", "cevik/no_bitmaps", FULL), ("early returns added to step B", CHAIN[2], CHAIN[2] + "/early_return")])


def layout():
    section("7.2", "Five code layouts of each version")
    e = Experiment("code_layout")
    names = {b: [b + x for x in ("", "/layout1", "/layout2", "/layout3", "/layout4")] for b in CHAIN}
    lines = []
    for title, a, b in [*zip(paper.NAMES, CHAIN, CHAIN[1:]), ("all steps", BASE, FULL)]:
        x = [e.speedup(i, j) for i in names[a] for j in names[b]]
        lines.append([title, gmean(x), min(x), max(x)])
    table(["", "mean of 25 pairs", "smallest", "largest"], lines)
    spread = []
    for b in CHAIN:
        x = [e.speedup(i, b) for i in names[b]]
        spread.append(max(x) / min(x))
    print(f"  the layout changes the speed of a version by at most {100 * (max(spread) - 1):.1f}%")


def orders():
    section("7.3", "Shares of the steps in all six orders of steps C, D and E: smallest, largest, mean (%)")
    for name in ("steps_sweep", "steps_one_config"):
        e = Experiment(name)
        print(" ", name)
        lines = []
        for title, steps in (("C", [2]), ("D", [3]), ("E", [4]), ("C and D", [2, 3])):
            line = [title]
            for f in (e.log_share, e.time_share):
                x = [sum(f(*p[i]) for i in steps) for p in ORDERS.values()]
                line += [f"{min(x):.0f}", f"{max(x):.0f}", f"{statistics.mean(x):.0f}"]
            lines.append(line)
        table(["step", "gain (log)", "", "", "saved time", "", ""], lines)
        print("  sleeping, against a version without and with the early returns")
        table(["steps C and D before E", "speedup", "% of saved time", "with early returns", "% of saved time"],
              [[title, e.speedup(a, b), f"{e.time_share(a, b):.0f}", e.speedup(a + "/early_return", b), f"{e.time_share(a + '/early_return', b):.0f}"] for title, a, b in BEFORE_E])
        share = {o: [100 * sum(e.time[a, t] - e.time[b, t] for a, b in p[2:4]) / (e.time[BASE, t] - e.time[FULL, t]) for t in e.traces] for o, p in ORDERS.items()}
        table(["C and D, % of saved time", *map(paper.short, e.traces)], [[o, *(f"{x:.0f}" for x in v)] for o, v in share.items()])


def several_cores():
    section("7.4", "More cores")
    times, cycles = {}, {}
    for r in rows("multicore.csv"):
        times.setdefault((r["config_kind"], int(r["cores"]), int(r["mix"]), r["binary"]), []).append(float(r["cpu_seconds"]))
    pairs = (("all steps", BASE, FULL), ("steps A to D", BASE, D), ("step E", D, FULL))
    table(["", *(p[0] for p in pairs)], [[f"{cores} cores, {'with' if kind == 'p' else 'no'} prefetching",
          *(gmean(statistics.median(times[kind, cores, m, a]) / statistics.median(times[kind, cores, m, b]) for m in range(6)) for _, a, b in pairs)]
          for cores in (1, 2, 4, 8) for kind in "mp"])
    # In a mix, every trace runs for the same number of cycles. The expected time is the sum of the single-core times per cycle.
    for r in rows("idle_updates.csv"):
        if r["binary"] == BASE:
            cycles.setdefault(r["trace"], []).append(float(r["cycles"]))
    e = Experiment("steps_one_config")
    traces = ["605.mcf_s-1536B", "602.gcc_s-1850B", "641.leela_s-1083B", "648.exchange2_s-1247B", "623.xalancbmk_s-202B", "620.omnetpp_s-874B", "619.lbm_s-3766B",
              "649.fotonik3d_s-8225B", "657.xz_s-3167B"]  # in the order of bench/traces.txt, which determines the random mixes
    r, mixes = random.Random(2708), []
    while len(mixes) < 6:
        m = r.sample(traces, 8)
        if sorted(m) not in [sorted(x) for x in mixes]:
            mixes.append(m)
    per_cycle = lambda b, t: e.time[b, t] / statistics.median(cycles[t])
    print("  expected for 8 cores without prefetching from the single-core runs:",
          ", ".join(f"{title} {gmean(sum(per_cycle(a, t) for t in m) / sum(per_cycle(b, t) for t in m) for m in mixes):.2f}" for title, a, b in pairs))
    print(f"  8 cores: the cycles without progress take at most {max(100 * idle_shares(x)[2] for x in rows('idle_updates_8_cores.csv')):.3f}% of the run time outside the updates")


def sensitivity():
    section("7.5", "Sensitivity")
    show(Experiment("expensive_prefetchers"), [(k, f"baseline/{k}", f"cevik/{k}") for k in ("spp_dev", "va_ampm_lite")])
    e = Experiment("without_promises")
    show(e, [(k, f"baseline/{k}", f"cevik/{k}") for k in ("all_promises", "prefetcher_silent", "no_promises")])
    for b in (BASE, FULL):
        print(f"  {b} is {e.speedup(b + '/no_promises', b + '/all_promises'):.2f} times slower without any promise")
    e = Experiment("steps_long")
    print(f"  120 million instructions: {e.speedup(BASE, FULL):.2f} {e.span(BASE, FULL)}, share of steps C and D {e.log_share(CHAIN[2], D):.0f}%, of step E {e.log_share(D, FULL):.0f}%")


def sessions():
    section("6.3", "The same experiments in a second session")
    first, second = Experiment("steps_one_config"), Experiment("steps_one_config_again")
    lines = [[title, first.speedup(a, b), second.speedup(a, b)] for title, a, b in [*zip(paper.NAMES, CHAIN, CHAIN[1:]), ("all steps", BASE, FULL)]]
    first, second = Experiment("from_original"), Experiment("from_original_again")
    lines += [[title, first.speedup(a, FULL if b is None else b), second.speedup(a, FULL if b is None else b)]
              for title, a, b in (("contiguous queues", "baseline_std_containers", BASE), ("original as distributed", "original_O3", None))]
    table(["", "first", "second"], lines)
    section("6.3", "Differences between the rounds")
    for name in ("steps_one_config", "steps_sweep"):
        e = Experiment(name)
        count = len(e.rounds[BASE, e.traces[0]])
        ratio = lambda a, b, r: gmean(e.rounds[a, t][r] / e.rounds[b, t][r] for t in e.traces)
        x = [ratio(BASE, FULL, r) for r in range(count)]
        y = max(100 * abs(ratio(a, b, r) / e.speedup(a, b) - 1) for a, b in zip(CHAIN, CHAIN[1:]) for r in range(count))
        print(f"  {name}: the total speedup of one round is between {min(x):.2f} and {max(x):.2f}; the speedup of a step in one round differs by at most {y:.2f}%")
    z = sorted(100 * abs(e.rounds[a, t][r] / e.rounds[b, t][r] / (e.time[a, t] / e.time[b, t]) - 1) for t in e.traces for a, b in zip(CHAIN, CHAIN[1:]) for r in range(count))
    print(f"  one step, one trace and one round of the sweep: 90% of the ratios differ by at most {z[-(-9 * len(z) // 10) - 1]:.2f}%, all by at most {z[-1]:.2f}%")
    x = {}
    for r in rows("idle_updates.csv"):
        if r["binary"] == BASE:
            x.setdefault(r["trace"], []).append(float(r["cpu_seconds_with_counters"]) / float(r["cpu_seconds"]))
    print(f"  the counters for idle updates make the baseline {gmean(map(statistics.median, x.values())):.2f} times slower")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--data", default=os.path.dirname(os.path.abspath(__file__)))
    paper.data = p.parse_args().data
    for f in (idle_time, sessions, ladder, release, steps, layout, orders, several_cores, sensitivity):
        f()
