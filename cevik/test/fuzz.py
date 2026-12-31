#!/usr/bin/env python3
"""Compare Cevik with the original ChampSim on random configurations and short random trace segments.

fuzz.py --original BIN --cevik BIN --traces DIR [--first N] [--last N] [--work DIR]

Both binaries must contain the modules in cevik/test/modules. Every seed draws 1 to 4 cores, one trace segment per core, a run length, and three
configurations. Each configuration runs three times: original, Cevik, and Cevik in shadow mode. The complete text and JSON output must be the same.
A configuration that the original itself cannot run (it stops on an assertion or a deadlock) is skipped and reported.
"""
import argparse
import copy
import json
import os
import random
import subprocess

from common import run, warnings

TIMERS = ["one_shot", "one_shot", "timer_correct"]


def configuration(base, r, cores, predictor=None):
    c = copy.deepcopy(base)
    c["num_cores"] = cores
    mixed_clocks = r.random() < 0.5
    core_list = []
    for _ in range(cores):
        o = dict(c["ooo_cpu"][0])
        o.update(
            rob_size=r.choice([24, 60, 200, 352, 600]), lq_size=r.choice([8, 40, 128]), sq_size=r.choice([4, 20, 72]), scheduler_size=r.choice([4, 60, 128]),
            fetch_width=r.choice([2, 6, 9]), decode_width=r.choice([2, 6]), dispatch_width=r.choice([1, 6]), execute_width=r.choice([1, 4, 6]),
            retire_width=r.choice([2, 5]), lq_width=r.choice([1, 2, 3]), sq_width=r.choice([1, 2]), mispredict_penalty=r.choice([1, 5, 20]),
            decode_latency=r.choice([1, 2]), dispatch_latency=r.choice([1, 3]), schedule_latency=r.choice([0, 2]), execute_latency=r.choice([0, 2]),
            ifetch_buffer_size=r.choice([16, 64, 100]), decode_buffer_size=r.choice([12, 32]), dispatch_buffer_size=r.choice([12, 32]),
            register_file_size=r.choice([100, 128, 300]), frequency=r.choice([4000, 3300, 1000]) if mixed_clocks else 4000)
        core_list.append(o)
    predictor = predictor or r.choice(["hashed_perceptron", "gshare", "bimodal", "perceptron", "decaying"])
    for o in core_list:
        o["branch_predictor"] = predictor
    c["ooo_cpu"] = core_list

    for name in ("L1I", "L1D", "L2C", "LLC", "ITLB", "DTLB", "STLB"):
        x = c[name]
        x["mshr_size"] = r.choice([4, 7, x["mshr_size"]])
        x["latency"] = r.choice([1, x["latency"], 25])
        x["max_tag_check"] = r.choice([1, 2, 5])
        x["max_fill"] = r.choice([1, 2])
        x["ways"] = r.choice([1, 4, x["ways"]])
        x["rq_size"] = r.choice([12, x["rq_size"]])
        x["wq_size"] = r.choice([12, x["wq_size"]])
        if name in ("L1D", "L2C", "LLC"):
            x["prefetch_as_load"] = r.random() < 0.3
            x["sets"] = r.choice([16, x["sets"] if name != "LLC" else 512])
            x["replacement"] = r.choice(["lru", "srrip", "drrip", "ship", "random", "time_based", "direct_writer", "direct_writer"])
            x["prefetch_activate"] = r.choice(["LOAD,PREFETCH", "LOAD", "LOAD,WRITE,RFO,PREFETCH"])
    c["L1D"]["prefetcher"] = r.choice(["no", "ip_stride", "next_line", "occupancy_aware"] + TIMERS)
    c["L1D"]["virtual_prefetch"] = r.random() < 0.6
    c["L2C"]["prefetcher"] = r.choice(["no", "spp_dev", "va_ampm_lite", "occupancy_aware", "ip_stride"] + TIMERS)
    c["LLC"]["prefetcher"] = r.choice(["no", "occupancy_aware", "next_line"] + TIMERS)
    c["L1I"]["prefetcher"] = r.choice(["no", "branch_hook", "next_line"])
    for name in ("L2C", "LLC"):
        if c[name]["replacement"] in ("drrip", "ship"):
            c[name]["sets"] = 2048
    if c["L1D"]["replacement"] in ("drrip", "ship"):
        c["L1D"]["replacement"] = "lru"
    # With a small MSHR, spp_dev accesses memory past the end of its confidence_q array, also in the original. Its output then depends on the memory allocator.
    if c["L2C"]["prefetcher"] == "spp_dev":
        c["L2C"]["mshr_size"] = 64
    if mixed_clocks:
        c["LLC"]["frequency"] = r.choice([4000, 1300])
        c["L2C"]["frequency"] = r.choice([4000, 2700])
        c["PTW"]["frequency"] = r.choice([4000, 1900])
    c["PTW"]["mshr_size"] = r.choice([1, 5])
    c["physical_memory"].update(channels=r.choice([1, 2]), ranks=r.choice([1, 2]), data_rate=r.choice([1600, 3200, 6400]), wq_size=r.choice([12, 64]),
                                rq_size=r.choice([12, 64]))
    c["virtual_memory"]["minor_fault_penalty"] = r.choice([1, 200])
    return c


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--original", required=True)
    p.add_argument("--cevik", required=True)
    p.add_argument("--traces", required=True, help="directory with *trace.xz files")
    p.add_argument("--base", default=os.path.join(here, "../bench/configs/d01.json"))
    p.add_argument("--first", type=int, default=1)
    p.add_argument("--last", type=int, default=100)
    p.add_argument("--work", default="/tmp/cevik-fuzz")
    a = p.parse_args()

    work = os.path.join(a.work, str(os.getpid()))
    os.makedirs(work, exist_ok=True)
    base = json.load(open(a.base))
    files = sorted(f for f in os.listdir(a.traces) if f.endswith("trace.xz"))
    valid = same = skipped = reported = 0
    for seed in range(a.first, a.last + 1):
        r = random.Random(91000 + seed)
        cores = r.choice([1, 1, 2, 3, 4])
        traces = []
        for core in range(cores):
            name, length, skip = r.choice(files), r.choice([15000, 60000]), r.choice([0, 100000])
            segment = f"{work}/trace{core}"
            subprocess.run(f"xz -dc '{os.path.join(a.traces, name)}' 2>/dev/null | tail -c +{skip * 64 + 1} | head -c {length * 64} > '{segment}'", shell=True)
            traces.append(segment)
        first = configuration(base, r, cores)
        configs = {"A": first, "B": configuration(base, r, cores, first["ooo_cpu"][0]["branch_predictor"]), "C": configuration(base, r, cores)}
        args = r.choice([["-w", "10000", "-i", "40000"], ["-w", "0"], ["-w", str(r.choice([1, 17777])), "-i", "30000"]])
        for name, c in configs.items():
            path = f"{work}/{name}.json"
            json.dump(c, open(path, "w"))
            original = run(a.original, path, args, traces, f"{work}/original{name}")
            if original.startswith("EXIT"):
                skipped += 1
                print("skipped: the original fails", seed, name, cores, "cores", original, flush=True)
                continue
            cevik = run(a.cevik, path, args, traces, f"{work}/cevik{name}")
            shadow = run(a.cevik, path, args, traces, f"{work}/shadow{name}", {"CHAMPSIM_SHADOW": "1"})
            w = warnings(f"{work}/shadow{name}")
            valid, same, reported = valid + 1, same + (original == cevik == shadow), reported + w
            if not original == cevik == shadow or w:
                print("DIFFERENT", seed, name, cores, "cores", args, original, cevik, shadow, "warnings", w, flush=True)
    print(f"seeds {a.first}-{a.last}: {valid} valid, {same} same, {skipped} skipped, {reported} shadow warnings")
    raise SystemExit(same != valid or reported != 0)


if __name__ == "__main__":
    main()
