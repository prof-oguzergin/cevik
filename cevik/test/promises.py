#!/usr/bin/env python3
"""Test the promise of a prefetcher that acts by itself at certain times.

promises.py --original BIN --cevik BIN --traces FILE...

Two modules make a correct promise: the output must be the same and the shadow mode must report nothing. Two modules make a wrong promise: the normal
output must differ, and the shadow mode must report it and must still give the output of the original. The module cycle_counter also makes a wrong promise, but the error stays inside the
module. The shadow mode cannot report it, but it gives the output of the original, so it differs from the normal mode.
"""
import argparse
import json
import os

from common import run, warnings

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument("--original", required=True)
p.add_argument("--cevik", required=True)
p.add_argument("--traces", required=True, nargs="+")
p.add_argument("--work", default="/tmp/cevik-promises")
a = p.parse_args()
os.makedirs(a.work, exist_ok=True)
base = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../bench/configs/d01.json")))
args, failed = ["-w", "100000", "-i", "300000"], 0
for module in ("timer_correct", "one_shot", "timer_wrong_now", "timer_wrong_next", "cycle_counter"):
    for level in ("L1D", "L2C", "LLC"):
        config = json.loads(json.dumps(base))
        config[level]["prefetcher"] = module
        path = f"{a.work}/{module}.{level}.json"
        json.dump(config, open(path, "w"))
        for trace in a.traces:
            out = f"{a.work}/{module}.{level}"
            original = run(a.original, path, args, [trace], out + ".original")
            normal = run(a.cevik, path, args, [trace], out + ".cevik")
            shadow = run(a.cevik, path, args, [trace], out + ".shadow", {"CHAMPSIM_SHADOW": "1"})
            w = warnings(out + ".shadow")
            expected = w > 0 and normal != original if "wrong" in module else normal != shadow and w == 0 if module == "cycle_counter" else normal == original and w == 0
            good = not original.startswith("EXIT") and shadow == original and expected
            failed += not good
            print("ok    " if good else "FAILED", module, level, os.path.basename(trace), "| normal mode", "same" if normal == original else "different",
                  "| shadow mode", "same" if shadow == original else "different", "| warnings", w, flush=True)
print("failed:", failed)
raise SystemExit(failed != 0)
