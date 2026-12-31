#!/usr/bin/env python3
"""Measure the processor time of several ChampSim binaries on the same traces and configurations.

run.py --binaries original=PATH cevik=PATH ... --configs FILE... --traces FILE... --rounds 10 --csv out.csv

The time is the user and system time of the process (wait4). In a round, all binaries run one after the other on the same core for each trace, and the
order shifts from round to round. The result is the median over the rounds for each trace and the geometric mean over the traces. The complete output
of all binaries must be the same.
"""
import argparse
import csv
import hashlib
import math
import os
import statistics
import subprocess
import sys

import quiet

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../test"))
from common import TIME  # noqa: E402


def simulate(binary, config, args, traces, preload):
    """Return the processor time and a digest of the text and JSON output, or EXIT<code> or NOJSON if the simulation failed."""
    out = f"/dev/shm/cevik-bench-{os.getpid()}"
    env = dict(os.environ, **({"LD_PRELOAD": preload} if preload else {}))
    p = subprocess.Popen([binary, *args, "--json", out + ".json", *(["--config", config] if config else []), *traces], env=env, stdout=open(out + ".txt", "wb"),
                         stderr=subprocess.DEVNULL)
    _, status, usage = os.wait4(p.pid, 0)
    p.returncode = os.waitstatus_to_exitcode(status)
    has_json = os.path.exists(out + ".json")
    text = open(out + ".txt", "rb").read() + (open(out + ".json", "rb").read() if has_json else b"")
    for end in (".txt", ".json"):
        if os.path.exists(out + end):
            os.unlink(out + end)
    digest = f"EXIT{p.returncode}" if p.returncode else hashlib.md5(TIME.sub(b"", text)).hexdigest()[:10] if has_json else "NOJSON"
    return usage.ru_utime + usage.ru_stime, digest


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--binaries", required=True, nargs="+", metavar="NAME=PATH")
    p.add_argument("--configs", required=True, nargs="+")
    p.add_argument("--traces", required=True, nargs="+")
    p.add_argument("--rounds", type=int, default=10)
    p.add_argument("-w", "--warmup-instructions", default="500000")
    p.add_argument("-i", "--simulation-instructions", default="2000000")
    p.add_argument("--preload", default="", help="memory allocator library for all binaries, for example libtcmalloc_minimal.so")
    p.add_argument("--csv", default="results.csv")
    a = p.parse_args()
    binaries = dict(x.split("=", 1) for x in a.binaries)
    names, times, digests = list(binaries), {}, {}
    args = ["-w", a.warmup_instructions, "-i", a.simulation_instructions]
    with open(a.csv, "w", newline="") as f:
        log = csv.writer(f)
        log.writerow(["trace", "config", "binary", "round", "cpu_seconds", "output_digest"])
        for n in range(a.rounds):
            for trace in a.traces:
                shift = n % len(names)
                runs = [(name, config) for name in names[shift:] + names[:shift] for config in a.configs]
                results = quiet.measure([lambda b=binaries[name], c=config: simulate(b, c, args, [trace], a.preload) for name, config in runs])
                total = dict.fromkeys(names, 0.0)
                for (name, config), (seconds, digest) in zip(runs, results):
                    log.writerow([os.path.basename(trace), os.path.basename(config), name, n, f"{seconds:.3f}", digest])
                    digests.setdefault((trace, config), set()).add(digest)
                    total[name] += seconds
                for name in names:
                    times.setdefault((trace, name), []).append(total[name])
                f.flush()
    median = {k: statistics.median(v) for k, v in times.items()}
    for name in names[1:]:
        ratio = [median[t, names[0]] / median[t, name] for t in a.traces]
        print(f"{name}: {math.exp(sum(map(math.log, ratio)) / len(ratio)):.2f} times the speed of {names[0]} ({min(ratio):.2f} to {max(ratio):.2f})")
    bad = [k for k, v in digests.items() if len(v) != 1 or min(v).startswith(("EXIT", "NOJSON"))]
    print("rejected runs:", quiet.rejected, "| different output:", len(bad))
    raise SystemExit(len(bad) != 0)


if __name__ == "__main__":
    main()
