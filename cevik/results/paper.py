#!/usr/bin/env python3
"""Compute the figures and tables with results of the paper from raw measurements.

paper.py [figure2 table2 table4 figure6 figure7 table5 figure8 figure9] [--data DIR] [--plots DIR]

Without a name, all of them are computed. --data is the directory with the raw measurements. The default is the directory of this script, which holds the
measurements of the paper. bench/reproduce.py writes new measurements in the same format. --plots also draws the figures (needs matplotlib).

The time of a version on a trace is the median over the rounds. A speedup is the geometric mean over the traces. The confidence intervals resample the
rounds of each trace (needs numpy). Without numpy, the intervals are left out.
"""
import argparse
import collections
import csv
import math
import os
import re
import statistics

try:
    import numpy as np
except ImportError:
    np = None

BASE, FULL = "baseline", "cevik"
CHAIN = [BASE, "baseline+A", "baseline+AB", "baseline+ABC", "baseline+ABCD", FULL]
NAMES = ["A messages", "B cache queues", "C instruction ring", "D load/store queues", "E sleeping"]


def version(steps):
    """The version with the steps A and B and the given ones of C, D and E"""
    name = "baseline+AB" + "".join(sorted(steps))
    return FULL if name == "baseline+ABCDE" else name


def pairs(order):
    """(slower version, faster version) for each of the steps A to E"""
    return [(BASE, "baseline+A"), ("baseline+A", "baseline+AB")] + [(version(order[:order.index(s)]), version(order[:order.index(s) + 1])) for s in "CDE"]


ORDERS = {", ".join(o): pairs(o) for o in ("CDE", "DCE", "CED", "DEC", "ECD", "EDC")}  # order of the last three steps
SHORT = {"exchange2", "fotonik3d", "gcc", "lbm", "leela", "mcf", "omnetpp", "xalancbmk", "xz"}
data = plots = None


def gmean(v):
    v = list(v)
    return math.exp(sum(map(math.log, v)) / len(v))


def rows(name):
    path = os.path.join(data, name)
    if not os.path.exists(path):
        raise SystemExit(f"{path} is missing. bench/reproduce.py writes it.")
    return csv.DictReader(open(path))


def short(trace):
    """605.mcf_s-1536B -> mcf"""
    m = re.match(r"\d+\.([a-z0-9]+)_[sr]", os.path.basename(trace))
    return m[1] if m and m[1] in SHORT else os.path.basename(trace).split(".champsimtrace")[0]


class Experiment:
    """The times of one experiment in single_core.csv."""

    def __init__(self, name):
        self.rounds = collections.defaultdict(list)
        for r in rows("single_core.csv"):
            if r["experiment"] == name:
                self.rounds[r["binary"], r["trace"]].append(float(r["cpu_seconds"]))
        if not self.rounds:
            raise SystemExit(f"The experiment {name} is missing in {data}/single_core.csv.")
        self.time = {k: statistics.median(v) for k, v in self.rounds.items()}
        self.traces = sorted({t for _, t in self.time}, key=short)

    def ratios(self, slow, fast):
        return [self.time[slow, t] / self.time[fast, t] for t in self.traces]

    def speedup(self, slow, fast):
        return gmean(self.ratios(slow, fast))

    def interval(self, slow, fast):
        if np is None:
            return ""
        random, total = np.random.default_rng(20261227), 0.0
        for t in self.traces:
            a, b = np.array(self.rounds[slow, t]), np.array(self.rounds[fast, t])
            i = random.integers(0, len(a), (10000, len(a)))
            total = total + np.log(np.median(a[i], 1) / np.median(b[i], 1))
        return "[{:.2f}, {:.2f}]".format(*np.percentile(np.exp(total / len(self.traces)), [2.5, 97.5]))

    def span(self, slow, fast):
        v = self.ratios(slow, fast)
        return f"({min(v):.2f}-{max(v):.2f})"

    def log_share(self, slow, fast):
        return 100 * math.log(self.speedup(slow, fast)) / math.log(self.speedup(BASE, FULL))

    def time_share(self, slow, fast):
        """Share of the saved time. The time of a trace is relative to its time in the baseline."""
        mean = {b: statistics.mean(self.time[b, t] / self.time[BASE, t] for t in self.traces) for b in (slow, fast, FULL)}
        return 100 * (mean[slow] - mean[fast]) / (1 - mean[FULL])


def table(header, lines):
    lines = [list(map(str, header))] + [[x if isinstance(x, str) else f"{x:.2f}" for x in l] for l in lines]
    width = [max(len(l[i]) for l in lines) for i in range(len(header))]
    for l in lines:
        print("  " + l[0].ljust(width[0]) + "".join("  " + x.rjust(w) for x, w in zip(l[1:], width[1:])))


def save(name, draw):
    if not plots:
        return
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    figure = draw(plt)
    figure.tight_layout()
    figure.savefig(os.path.join(plots, name + ".pdf"))
    plt.close(figure)


def idle_shares(r):
    """Shares of a row of idle_updates.csv: idle updates among all updates, their run time, and the other run time in cycles without progress.
    The cost of the counters is subtracted. The time-stamp counter is read after each call of a unit and twice more in each cycle."""
    x = {k: float(y) for k, y in r.items() if k not in ("trace", "binary", "config_kind")}
    read = x["ticks_per_counter_read"]
    total = x["ticks_total"] - read * (x["updates"] + x["calls_without_update"] + 2 * x["cycles"])
    outside = x["ticks_outside_updates_in_cycles_without_progress"] - read * (x["calls_without_update_in_cycles_without_progress"] + 2 * x["cycles_without_progress"])
    return x["idle_updates"] / x["updates"], (x["ticks_in_idle_updates"] - read * x["idle_updates"]) / total, outside / total


def idle(version=BASE):
    """the shares for each trace"""
    v = collections.defaultdict(list)
    for r in rows("idle_updates.csv"):
        if r["binary"] == version:
            v[r["trace"]].append(idle_shares(r))
    return {short(t): [statistics.median(x[i] for x in v[t]) for i in (0, 1, 2)] for t in sorted(v, key=short)}


def figure2():
    """Idle updates in the tuned baseline"""
    v = {t: [100 * x[0], 100 * x[1]] for t, x in idle().items()}
    v["mean"] = [statistics.mean(x[i] for x in v.values()) for i in (0, 1)]
    table(["trace", "% of updates", "% of run time"], [[t, f"{a:.0f}", f"{b:.0f}"] for t, (a, b) in v.items()])

    def draw(plt):
        figure, ax = plt.subplots(figsize=(7, 2.6))
        for i, label in enumerate(("idle share of all updates", "idle share of the run time")):
            ax.bar([x + .4 * i for x in range(len(v))], [y[i] for y in v.values()], .38, label=label)
        ax.set_xticks([x + .2 for x in range(len(v))], v)
        ax.set_ylabel("share (%)")
        ax.legend()
        return figure
    save("figure2", draw)


def table2():
    """Tests for identical output"""
    n = collections.Counter()
    same = collections.Counter()
    for r in rows("identity.csv"):
        n[r["set"], r["binary"]] += 1
        same[r["set"], r["binary"]] += r["text_output"] == r["json_output"] == "same"
    groups = collections.defaultdict(lambda: [0, 0])
    for (s, b), k in n.items():
        identical = same[s, b]
        if s == "steps":
            s = "steps, shadow mode" if b.endswith("shadow_mode") else "steps" if b in [*CHAIN, "baseline+ABD", "baseline+ABE", "baseline+ABCE", "baseline+ABDE"] else "steps, variants"
        groups[s][0] += identical
        groups[s][1] += k
    path = os.path.join(data, "identity_counts.csv")
    if os.path.exists(path):
        for r in csv.DictReader(open(path)):
            groups[r["set"]][0] += int(r["identical"])
            groups[r["set"]][1] += int(r["pairs"])
    table(["set", "identical", "pairs"], [[s, str(a), str(b)] for s, (a, b) in groups.items()] + [["total", *(str(sum(x[i] for x in groups.values())) for i in (0, 1))]])


def table4():
    """From the original ChampSim to Cevik in the base configuration"""
    e, s = Experiment("from_original"), Experiment("steps_one_config")
    speed = {b: gmean(2500 / e.time[b, t] for t in e.traces) for b in {b for b, _ in e.time}}  # 2.5 million instructions
    lines = [[b, f"{speed[b]:.0f}", e.speedup(b, FULL), e.span(b, FULL)] for b in ("original_O3", "original", "baseline_std_containers", BASE)]
    lines += [["  " + b, f"{speed[BASE] * s.speedup(BASE, b):.0f}", s.speedup(b, FULL), s.span(b, FULL)] for b in CHAIN[1:-1]]
    lines += [["  " + FULL, f"{speed[FULL]:.0f}", 1.0, ""], ["cevik_O3", f"{speed['cevik_O3']:.0f}", e.speedup("cevik_O3", FULL), e.span("cevik_O3", FULL)]]
    table(["version", "thousand instr./s", "Cevik is faster by", "range over traces"], lines)


def figure6():
    """Speedup for each trace in the sweep"""
    e = Experiment("steps_sweep")
    lines = [[short(t), *(e.time[a, t] / e.time[b, t] for a, b in zip(CHAIN, CHAIN[1:])), e.time[BASE, t] / e.time[FULL, t]] for t in e.traces]
    lines.append(["geomean", *(e.speedup(a, b) for a, b in zip(CHAIN, CHAIN[1:])), e.speedup(BASE, FULL)])
    table(["trace", *(n.split()[0] for n in NAMES), "Cevik"], lines)

    def draw(plt):
        figure, ax = plt.subplots(figsize=(7, 2.8))
        bottom = [1.0] * len(lines)
        for i, name in enumerate(NAMES, 1):
            top = [b * l[i] for b, l in zip(bottom, lines)]
            ax.bar([l[0] for l in lines], [t - b for t, b in zip(top, bottom)], bottom=bottom, label=name)
            bottom = top
        ax.set_yscale("log")
        ax.set_ylim(1, 3.6)
        ax.set_ylabel("speedup over tuned (log)")
        ax.tick_params(axis="x", labelsize=7)
        ax.legend(fontsize=6, ncols=3)
        return figure
    save("figure6", draw)


def figure7():
    """The gain of each step"""
    done = []
    for title, name in (("sweep of 12 configurations", "steps_sweep"), ("base configuration", "steps_one_config")):
        e = Experiment(name)
        print(" ", title)
        pairs = [*zip(NAMES, CHAIN, CHAIN[1:]), ("all steps", BASE, FULL)]
        table(["step", "speedup", "95% interval", "range over traces", "speed after", "% of gain (log)", "% of saved time"],
              [[n, e.speedup(a, b), e.interval(a, b), e.span(a, b), e.speedup(BASE, b), f"{round(e.log_share(a, b))}", f"{round(e.time_share(a, b))}"] for n, a, b in pairs])
        done.append([1.0] + [e.speedup(BASE, b) for b in CHAIN[1:]])

    def draw(plt):
        figure, ax = plt.subplots(figsize=(7, 2.6))
        v = done[0]
        ax.bar(["Tuned", *("+" + n for n in NAMES)], v, color="lightgray")
        for i in range(1, 6):
            ax.bar(i, v[i] - v[i - 1], bottom=v[i - 1])
            ax.text(i, v[i], f"{v[i]:.2f}", ha="center", va="bottom")
        ax.set_yscale("log")
        ax.set_ylim(.95, 2.9)
        ax.set_ylabel("speedup over tuned (log)")
        ax.tick_params(axis="x", labelsize=6)
        return figure
    save("figure7", draw)


def table5():
    """Steps C, D and E in all six orders, in the sweep"""
    e = Experiment("steps_sweep")
    kept = {o: [(a + "/early_return", b) for a, b in p if b == version(o.replace(", ", "")[:o.replace(", ", "").index("E") + 1])] for o, p in ORDERS.items()}  # step E after a version with the early returns
    table(["order", "C", "", "D", "", "E", "", "E, early returns kept", ""], [[o, *(x for a, b in p[2:] + kept[o] for x in (e.speedup(a, b), e.interval(a, b)))] for o, p in ORDERS.items()])


def figure8():
    """Shares of the steps in the total gain, for all six orders of steps C, D and E"""
    e = Experiment("steps_sweep")
    v = {o: [[f(a, b) for a, b in p] for f in (e.log_share, e.time_share)] for o, p in ORDERS.items()}
    for i, title in enumerate(("% of the gain, logarithmic scale", "% of the saved run time")):
        print(" ", title)
        table(["order", *(n.split()[0] for n in NAMES)], [[o, *(f"{round(y)}" for y in x[i])] for o, x in v.items()]
              + [["mean", *(f"{round(statistics.mean(x[i][k] for x in v.values()))}" for k in range(5))]])

    def draw(plt):
        figure, axes = plt.subplots(1, 2, figsize=(7, 2.8), sharey=True)
        for i, ax in enumerate(axes):
            left = [0.0] * len(v)
            for k, name in enumerate(NAMES):
                width = [x[i][k] for x in v.values()]
                ax.barh(list(v), width, left=left, label=name)
                left = [a + b for a, b in zip(left, width)]
            ax.invert_yaxis()
            ax.set_xlabel(("share of the gain, log (%)", "share of the saved run time (%)")[i])
        axes[0].legend(fontsize=5)
        return figure
    save("figure8", draw)


def figure9():
    """1 to 8 simulated cores"""
    times = collections.defaultdict(list)
    for r in rows("multicore.csv"):
        times[r["config_kind"], int(r["cores"]), int(r["mix"]), r["binary"]].append(float(r["cpu_seconds"]))
    time = {k: statistics.median(v) for k, v in times.items()}
    lines = []
    for kind, title in (("m", "no prefetching"), ("p", "with prefetching")):
        for n in sorted({k[1] for k in time}):
            mixes = sorted({k[2] for k in time if k[:2] == (kind, n)})
            r = {b: [time[kind, n, m, BASE] / time[kind, n, m, b] for m in mixes] for b in (CHAIN[4], FULL)}
            lines.append([title, str(n), gmean(r[CHAIN[4]]), gmean(r[FULL]), min(r[FULL]), max(r[FULL])])
    table(["", "cores", "steps A to D", "Cevik", "min", "max"], lines)

    def draw(plt):
        figure, axes = plt.subplots(1, 2, figsize=(7, 2.6), sharey=True)
        for ax, title in zip(axes, ("no prefetching", "with prefetching")):
            v = [l for l in lines if l[0] == title]
            ax.bar([l[1] for l in v], [l[3] for l in v], yerr=[[l[3] - l[4] for l in v], [l[5] - l[3] for l in v]], capsize=3, label="added by step E")
            ax.bar([l[1] for l in v], [l[2] for l in v], label="steps A to D")
            ax.set_title(title, fontsize=9)
            ax.set_xlabel("simulated cores")
        axes[0].set_ylabel("speedup over tuned")
        axes[0].legend(fontsize=6)
        return figure
    save("figure9", draw)


ALL = [figure2, table2, table4, figure6, figure7, table5, figure8, figure9]
if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("names", nargs="*", metavar="name", help="for example figure7; the default is all")
    p.add_argument("--data", default=os.path.dirname(os.path.abspath(__file__)))
    p.add_argument("--plots", help="directory for the drawn figures")
    a = p.parse_args()
    data, plots, known = a.data, a.plots, {f.__name__: f for f in ALL}
    if plots:
        os.makedirs(plots, exist_ok=True)
    for name in a.names or known:
        if name not in known:
            p.error(f"unknown name {name}; known names: {' '.join(known)}")
        print(f"\n{name[:-1].capitalize()} {name[-1]}: {known[name].__doc__}")
        known[name]()
