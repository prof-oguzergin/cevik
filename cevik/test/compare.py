#!/usr/bin/env python3
"""Compare the complete output of two ChampSim binaries on your own configurations and traces.

compare.py --original BIN --cevik BIN --configs FILE... --traces FILE... [-w N] [-i N]

Each trace is run alone with each single-core configuration. For a configuration with more cores, the list of traces is repeated until every core has one.
"""
import argparse
import json
import os

from common import run, warnings

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument("--original", required=True)
p.add_argument("--cevik", required=True)
p.add_argument("--configs", required=True, nargs="+")
p.add_argument("--traces", required=True, nargs="+")
p.add_argument("-w", "--warmup-instructions", default="500000")
p.add_argument("-i", "--simulation-instructions", default="2000000")
p.add_argument("--timeout", type=int, default=3600)
p.add_argument("--work", default="/tmp/cevik-compare")
a = p.parse_args()
os.makedirs(a.work, exist_ok=True)
args, total, failed = ["-w", a.warmup_instructions, "-i", a.simulation_instructions], 0, 0
for config in a.configs:
    c = json.load(open(config))
    cores = c.get("num_cores", 1)
    for traces in ([[t] for t in a.traces] if cores == 1 else [(a.traces * cores)[:cores]]):
        original = run(a.original, config, args, traces, f"{a.work}/original", timeout=a.timeout)
        normal = run(a.cevik, config, args, traces, f"{a.work}/cevik", timeout=a.timeout)
        shadow = run(a.cevik, config, args, traces, f"{a.work}/shadow", {"CHAMPSIM_SHADOW": "1"}, timeout=a.timeout)
        w = warnings(f"{a.work}/shadow")
        good = original == normal == shadow and w == 0 and not original.startswith("EXIT")
        total, failed = total + 1, failed + (not good)
        print("same     " if good else "DIFFERENT", os.path.basename(config), *map(os.path.basename, traces), *([] if good else [original, normal, shadow, w]), flush=True)
print(f"{total} runs, {failed} different")
raise SystemExit(failed != 0)
