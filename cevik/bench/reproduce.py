#!/usr/bin/env python3
"""Repeat the measurements of the paper.

reproduce.py --traces DIR --out DIR [--rounds-scale X] STAGE...

Stages, in this order:
  platform     check the traces and write a description of the machine to OUT/platform.txt
  build        build all versions in OUT/trees and copy the binaries to OUT/bin
  tests        compare the output with the original                        (Table 2)
  sanitize     random configurations with the address and undefined-behavior sanitizers  (Section 5)
  idle         count updates without progress                              (Figure 2, Section 7.2)
  one          all versions in the base configuration, 10 rounds           (Table 4, Figure 7)
  original     from the original ChampSim to Cevik, 10 rounds              (Table 4)
  sweep        all versions in twelve configurations, 3 rounds             (Figures 6, 7 and 8, Table 5)
  multicore    1 to 8 cores, 3 rounds                                      (Figure 9)
  variants     versions with one change undone, 10 rounds                  (Section 7.2)
  layout       five code layouts of each version, 3 rounds                 (Section 7.2)
  silent       modules without promises, 10 rounds                         (Section 7.5)
  prefetchers  prefetchers with expensive functions, 10 rounds             (Section 7.5)
  long         120 million instructions, 1 round                           (Section 7.5)
  release      release 2026-04 of ChampSim, 3 rounds                       (Section 7.1)
  repeat       the stages one and original again, 5 rounds; run it at another time  (Section 6.3)

"all" runs all stages. Then compute a figure or a table, for example:  cevik/results/paper.py figure7 --data OUT

DIR has to contain the traces listed in cevik/bench/traces.txt. Run the script from a git clone with all tags, after vcpkg has installed the libraries
(see CEVIK.md). The times are written to OUT/single_core.csv, OUT/multicore.csv and OUT/idle_updates.csv. A stage that was interrupted continues where it
stopped and repeats what failed (see OUT/problems.txt), so use a new directory for a new measurement. --rounds-scale 0.3 makes a short trial with fewer rounds. The build and the tests use --jobs
processes at the same time. The measurements run one simulation at a time and need a quiet machine.

The script ends with an error if a build or a simulation fails or if outputs that must be identical are different.
"""
import argparse
import concurrent.futures
import csv
import glob
import hashlib
import json
import os
import platform
import random
import re
import shlex
import shutil
import subprocess
import sys
import threading

import quiet

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.dirname(os.path.dirname(here))
sys.path.insert(0, os.path.join(here, "../test"))
import run as bench  # noqa: E402
from common import digest, start, warnings  # noqa: E402

TRACES = {l.split()[0]: l.split()[1:] for l in open(os.path.join(here, "traces.txt")) if l.strip() and not l.startswith("#")}  # name -> use, size, SHA-256
EVALUATION = [t for t, x in TRACES.items() if x[0] == "evaluation"]
TRAINING = [t for t, x in TRACES.items() if x[0] == "training"]
TEST = [t for t, x in TRACES.items() if x[0] == "test"]
# version -> git tag
CHAIN = {"baseline": "step-0-baseline", "baseline+A": "step-A", "baseline+AB": "step-B", "baseline+ABC": "step-C", "baseline+ABCD": "step-D", "cevik": "step-E"}
STEPS = {**CHAIN, "baseline+ABD": "order-ABD", "baseline+ABE": "order-ABE", "baseline+ABCE": "order-ABCE", "baseline+ABDE": "order-ABDE"}
OTHERS = {"original": "original", "baseline_std_containers": "baseline-std-containers"}
VARIANTS = {  # version -> (git tag, switches of inc/build_switches.h)
    "baseline+AB/early_return": ("step-B", "-DCHAMPSIM_EARLY_RETURN=1"),
    "baseline+ABC/early_return": ("step-C", "-DCHAMPSIM_EARLY_RETURN=1"),
    "baseline+ABD/early_return": ("order-ABD", "-DCHAMPSIM_EARLY_RETURN=1"),
    "baseline+ABCD/early_return": ("step-D", "-DCHAMPSIM_EARLY_RETURN=1"),
    "cevik/no_tag_array": ("step-E", "-DCHAMPSIM_TAG_ARRAY=0"),
    "cevik/no_bitmaps": ("step-E", "-DCHAMPSIM_BITMAPS=0")}
EARLY_RETURN = [v for v in VARIANTS if v.endswith("early_return")]
SILENT = {"prefetcher/ip_stride": "prefetcher_cycle_is_idle", "replacement/lru": "replacement_keeps_blocks",
          "branch/hashed_perceptron": "predicts_branches_only"}  # module -> its promise
RELEASE = "2026-04"
SWEEP = [f"d{i:02}" for i in range(1, 13)]
SHORT, USUAL, LONG = ["-w", "200000", "-i", "600000"], ["-w", "500000", "-i", "2000000"], ["-w", "20000000", "-i", "100000000"]
problems = []


def problem(*text):
    """Report a problem. The rows of a failed comparison are not kept, so the same command repeats it."""
    problems.append(" ".join(map(str, text)))
    with open(os.path.join(a.out, "problems.txt"), "a") as f:
        f.write(problems[-1] + "\n")
    print("PROBLEM:", problems[-1], flush=True)


def config(name):
    return os.path.join(here, "configs", name + ".json")


def trace(name):
    return os.path.join(a.traces, name + ".champsimtrace.xz")


def binary(name):
    return os.path.join(a.out, "bin", name.replace("/", "."))


def rounds(n):
    return max(1, round(n * a.rounds_scale))


def rotated(items, n):
    n %= len(items)
    return items[n:] + items[:n]


class Table:
    """A CSV file. The rows of one group are written together, and their first columns are the key of the group."""

    def __init__(self, name, header, key):
        path, self.key, self.lock = os.path.join(a.out, name), key, threading.Lock()
        self.done = set()
        if os.path.exists(path):
            self.done = {tuple(r[:key]) for r in csv.reader(open(path))}
        self.file = open(path, "a", newline="")
        self.writer = csv.writer(self.file)
        if not self.done:
            self.writer.writerow(header)

    def has(self, *key):
        return tuple(map(str, key)) in self.done

    def add(self, rows):
        with self.lock:
            self.writer.writerows(rows)
            self.file.flush()
            self.done.update(tuple(map(str, r[:self.key])) for r in rows)


def describe_platform():
    for name, (_, size, sha) in TRACES.items():
        h = hashlib.sha256()
        with open(trace(name), "rb") as f:
            for block in iter(lambda: f.read(1 << 20), b""):
                h.update(block)
        if h.hexdigest() != sha:
            problem("the trace", name, "differs from the trace of the paper")
    commands = [["uname", "-srvm"], ["lscpu"], ["free", "-h"], ["g++", "--version"], ["ldd", "--version"]]
    with open(os.path.join(a.out, "platform.txt"), "w") as f:
        f.write(f"{platform.platform()}\nmemory allocator: {a.preload or 'standard'}\n")
        for c in commands:
            f.write("\n$ " + " ".join(c) + "\n" + subprocess.run(c, capture_output=True, text=True).stdout)
        f.write("\n# git tree of each version: a checksum of its source code that does not depend on the history\n")
        for tag in [*OTHERS.values(), *STEPS.values(), RELEASE]:
            f.write(tag + " " + subprocess.run(["git", "-C", root, "log", "-1", "--format=%T", tag], capture_output=True, text=True).stdout.strip() + "\n")


def tree(tag, name=None):
    path = os.path.join(a.out, "trees", name or tag)
    if not os.path.exists(path):
        shutil.rmtree(path + ".new", ignore_errors=True)  # left by an interrupted run
        os.makedirs(path + ".new")
        archive = subprocess.Popen(["git", "-C", root, "archive", tag], stdout=subprocess.PIPE)
        subprocess.run(["tar", "x", "-C", path + ".new"], stdin=archive.stdout, check=True)
        if archive.wait():
            raise SystemExit(f"git archive {tag} failed. Does the clone have the tag? The tag {RELEASE} is in the repository of ChampSim.")
        os.symlink(os.path.join(root, "vcpkg_installed"), os.path.join(path + ".new", "vcpkg_installed"))
        os.rename(path + ".new", path)
    return path


def make(path, name, *options):
    if not os.path.exists(binary(name)):
        out = os.path.join(path, ".build-" + name.replace("/", "-"))
        os.makedirs(out + "/obj/external", exist_ok=True)  # the makefile does not create this directory
        with open(binary(name) + ".log", "w") as log:
            subprocess.run(["make", "-C", path, f"-j{a.jobs}", f"OBJ_ROOT={out}/obj", f"BIN_ROOT={out}/bin", *options], stdout=log, stderr=log, check=True)
        shutil.copy(out + "/bin/champsim", binary(name))


def optimized(path, name, defines=""):
    if not os.path.exists(binary(name)):
        env = {**os.environ, "TREE": path, "JOBS": str(a.jobs), "DEFINES": defines}
        subprocess.run([os.path.join(here, "build_optimized.sh"), *map(trace, TRAINING)], env=env, check=True)
        shutil.copy(path + "/bin/champsim-optimized", binary(name))


def link_again(path, name, number):
    """Link the objects of an optimized build in another order and with different padding, which moves the functions to other addresses."""
    if os.path.exists(binary(f"{name}/layout{number}")):
        return
    command = [shlex.split(l) for l in open(path + "/.optimized/use.log") if l.startswith("g++") and " -o .optimized/bin/champsim " in l][-1]
    r = random.Random(5100 + number)
    places = [i for i, x in enumerate(command) if x.endswith(".o")]
    objects = [command[i] for i in places]
    r.shuffle(objects)
    for i, x in zip(places, objects):
        command[i] = x
    padding = f"{path}/.optimized/padding{number}.s"
    with open(padding, "w") as f:
        f.write(f'.section .text.hot,"ax",@progbits\n.skip {16 * r.randrange(1, 512)},0xcc\n.text\n.skip {16 * r.randrange(1, 512)},0xcc\n'
                '.section .note.GNU-stack,"",@progbits\n')
    command[command.index("-o") + 1] = binary(f"{name}/layout{number}")
    command.insert(places[0], padding)
    subprocess.run(command, cwd=path, check=True, stderr=subprocess.DEVNULL)


def add_silent_modules(path):
    """Copy three modules under a new name and remove their promises."""
    for module, promise in SILENT.items():
        name, target = os.path.basename(module), os.path.join(path, module + "_silent")
        if os.path.exists(target):
            continue
        os.makedirs(target)
        for f in os.listdir(os.path.join(path, module)):
            text = open(os.path.join(path, module, f)).read()
            text = "".join(l for l in text.splitlines(True) if promise not in l)
            text = re.sub(rf"\b{name}\b", name + "_silent", text)
            text = re.sub(r"\b(ip_stride|lru|hp)_register\b", r"\1_silent_register", text).replace(name.upper() + "_H", name.upper() + "_SILENT_H")
            open(os.path.join(target, re.sub(rf"^{name}\.", name + "_silent.", f)), "w").write(text)


def build_release():
    """The release 2026-04 reads its configuration when it is built."""
    path = tree(RELEASE)
    c = json.load(open(config("d01")))
    memory = c["physical_memory"]
    for k in ("CAS", "RCD", "RP", "RAS"):  # the same latencies have other names in this version
        memory["t" + k] = memory.pop("n" + k)
    c["executable_name"] = "champsim"
    json.dump(c, open(path + "/paper.json", "w"), indent=1)

    def build_with(flags, log):
        shutil.rmtree(path + "/.csconfig", ignore_errors=True)
        with open(os.path.join(a.out, "bin", log + ".log"), "w") as f:
            subprocess.run([sys.executable, "config.sh", "--bindir", path + "/bin", "paper.json"], cwd=path, stdout=f, stderr=f, check=True)
            subprocess.run(["make", f"-j{a.jobs}", "CXXFLAGS=" + flags, "LDFLAGS=" + flags], cwd=path, stdout=f, stderr=f, check=True)

    if not os.path.exists(binary("release_O3")):
        build_with("-O3", "release_O3")
        shutil.copy(path + "/bin/champsim", binary("release_O3"))
    if not os.path.exists(binary("release")):
        flags = "-O3 -march=native -ffp-contract=off -frounding-math -flto=1"
        build_with(f"{flags} -fprofile-generate={path}/.profile -fprofile-update=single", "release.generate")
        shutil.rmtree(path + "/.profile", ignore_errors=True)
        for t in TRAINING:
            subprocess.run([path + "/bin/champsim", *SHORT, trace(t)], stdout=subprocess.DEVNULL, check=True)
        build_with(f"{flags} -fprofile-use={path}/.profile -fprofile-correction -Wno-missing-profile", "release")
        shutil.copy(path + "/bin/champsim", binary("release"))


def build():
    os.makedirs(os.path.join(a.out, "bin"), exist_ok=True)
    for name, tag in {**OTHERS, **STEPS}.items():
        print("build", name, flush=True)
        path = tree(tag)
        optimized(path, name)
        if name in ("original", "cevik"):
            make(path, name + "_O3")
            make(path, name + "_tests", "CXXFLAGS=-O2", "EXTERNAL_MODULE_DIR=" + os.path.join(root, "cevik/test/modules"))
        if name in CHAIN:
            for number in (1, 2, 3, 4):
                link_again(path, name, number)
            counted = tree(tag, tag + "-counters")
            if "__rdtsc" not in open(counted + "/src/champsim.cc").read():
                subprocess.run([sys.executable, os.path.join(here, "idle_counter.py"), counted], check=True)
            optimized(counted, name + "/counters")
        if name in ("baseline", "cevik"):
            silent = tree(tag, tag + "-silent")
            add_silent_modules(silent)
            optimized(silent, name + "/silent")
    for name, (tag, defines) in VARIANTS.items():
        print("build", name, flush=True)
        optimized(tree(tag, name.replace("/", "-")), name, defines)
    print("build release", flush=True)
    build_release()


def mixes(cores):
    """Six different random mixes of the traces"""
    r, found = random.Random(2700 + cores), []
    while len(found) < 6:
        m = r.sample(EVALUATION, cores)
        if sorted(m) not in [sorted(x) for x in found]:
            found.append(m)
    return found


def tests():
    """Compare the output with the original. a.jobs simulations run at the same time."""
    work = os.path.join(a.out, "tests")
    os.makedirs(work, exist_ok=True)
    result = Table("identity.csv", ["set", "binary", "case", "text_output", "json_output"], 3)
    cases = {}  # (configuration, arguments, traces) -> versions to compare with one run of the original

    def compare(group, name, cfg, args, traces, shadow=False, own_cfg=None):
        label = name + ("/shadow_mode" if shadow else "")
        case = " ".join([own_cfg or cfg, *(os.path.basename(t).split(".champsimtrace")[0] for t in traces)])
        if not result.has(group, label, case):
            cases.setdefault((cfg, tuple(args), tuple(traces)), []).append((group, name, label, case, shadow, own_cfg or cfg))

    def output(name, cfg, args, traces, out, shadow=False):
        """The text and the JSON output without the run time, and the exit code"""
        code = start(binary(name), config(cfg), args, traces, out, {"CHAMPSIM_SHADOW": "1"} if shadow else None, 14400).wait()
        if code != 0 or not os.path.exists(out + ".json"):
            return None
        return bench.TIME.sub(b"", open(out + ".txt", "rb").read()), open(out + ".json", "rb").read()

    def run_case(number, case):
        cfg, args, traces = case
        out, rows = os.path.join(work, f"run{number}"), []
        original = output("original_O3", cfg, args, traces, out)
        if original is None:
            problem("the original failed:", cfg, *traces)
            return
        for group, name, label, text, shadow, own_cfg in cases[case]:
            mine = output(name, own_cfg, args, traces, out, shadow)
            same = ["same" if mine is not None and x == y else "DIFFERENT" for x, y in zip(original, mine or (None, None))]
            if shadow and warnings(out):
                same = ["DIFFERENT"] * 2
            if "DIFFERENT" in same:
                problem("different output:", group, label, text)
            else:
                rows.append([group, label, text, *same])
        for suffix in (".txt", ".json", ".err"):
            if os.path.exists(out + suffix):
                os.unlink(out + suffix)
        result.add(rows)

    two = [trace("605.mcf_s-1536B"), trace("623.xalancbmk_s-202B")]
    for t in EVALUATION:
        compare("long", "cevik", "d01", LONG, [trace(t)])
    for cores in (8, 4, 2, 1):
        for m in mixes(cores):
            for kind in "mp":
                if cores >= 4:
                    compare("multicore", "cevik", f"{kind}{cores}", USUAL, [*map(trace, m)])
                for name in ("baseline", "baseline+ABCD", "cevik"):
                    compare("1, 2, 4 and 8 cores, short", name, f"{kind}{cores}", ["-w", "100000", "-i", "400000"], [*map(trace, m)])
    for cfg in SWEEP:
        for t in EVALUATION:
            compare("sweep", "cevik", cfg, USUAL, [trace(t)])
    layouts = [f"{name}/layout{1 + i % 4}" for i, name in enumerate(CHAIN)]
    for cfg in SWEEP + ["a03", "a02"]:
        for t in two:
            for name in [*STEPS, "cevik_O3", *VARIANTS, *layouts]:
                compare("steps", name, cfg, SHORT, [t])
            for name in ("cevik", "baseline+ABE", "baseline+ABCE", "baseline+ABDE"):
                compare("steps", name, cfg, SHORT, [t], shadow=True)
    for t in two:
        for cfg in ("q1", "q2"):
            for name in ("baseline/silent", "cevik/silent"):
                compare("modules without promises", name, "d04", SHORT, [t], own_cfg=cfg)
            compare("modules without promises", "cevik/silent", "d04", SHORT, [t], shadow=True, own_cfg=cfg)

    direct_writer = []
    for number, changes in enumerate(({"L2C": {}}, {"LLC": {"sets": 512}, "L2C": {"sets": 64}}, {"L1D": {}}), 1):
        c = json.load(open(config("d01")))
        for level, options in changes.items():
            c[level].update(options, replacement="direct_writer")
        direct_writer.append(os.path.join(work, f"direct_writer{number}.json"))
        json.dump(c, open(direct_writer[-1], "w"))

    def script(name, *options):
        """Run a script of cevik/test and return its text output."""
        command = [sys.executable, os.path.join(here, "../test", name + ".py"), "--original", binary("original_tests"), "--cevik", binary("cevik_tests"), *options]
        r = subprocess.run([*command, "--work", os.path.join(work, name)], capture_output=True, text=True)
        open(os.path.join(work, name + ".txt"), "a").write(r.stdout + r.stderr)
        if r.returncode != 0:
            problem(name + ".py reports an error, see", os.path.join(work, name + ".txt"))
        return r.stdout

    with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
        waiting = [pool.submit(run_case, number, case) for number, case in enumerate(cases)]
        counts = Table("identity_counts.csv", ["set", "pairs", "identical"], 1)
        labels = ["random configurations, with and without shadow mode", "replacement policy that writes to blocks, with and without shadow mode",
                  "prefetchers with a correct promise, with and without shadow mode"]
        if not counts.has(labels[0]):
            random_tests = [pool.submit(script, "fuzz", "--traces", a.traces, "--first", str(i), "--last", str(i + 4)) for i in range(1, 101, 5)]
            writes = pool.submit(script, "compare", "--configs", *direct_writer, "--traces", trace(TEST[0]), two[0], "-w", "100000", "-i", "300000")
            promises = pool.submit(script, "promises", "--traces", trace(TEST[0]), two[0])
            found = [re.search(r"(\d+) valid, (\d+) same", r.result()) for r in random_tests]
            total, bad = map(int, re.search(r"(\d+) runs, (\d+) different", writes.result()).groups())
            correct = [line for line in promises.result().splitlines() if " timer_correct " in line or " one_shot " in line]
            rows = [[labels[0], sum(int(x[1]) for x in found), sum(int(x[2]) for x in found)], [labels[1], total, total - bad],
                    [labels[2], len(correct), sum(line.startswith("ok") for line in correct)]]
            if all(pairs == same for _, pairs, same in rows):  # otherwise the scripts have reported the problem
                counts.add([[label, 2 * pairs, 2 * same] for label, pairs, same in rows])
        for r in concurrent.futures.as_completed(waiting):
            r.result()


def sanitize():
    """Random configurations with a build that stops at an invalid memory access or at undefined behavior

    One message is expected. The module spp_dev of ChampSim, which Cevik does not change, shifts a negative number to the left. C++17 does not define
    the result, but GCC does. The build therefore reports such shifts and continues, and a report from any other file is a problem.
    """
    path, name = tree("step-E", "step-E-sanitized"), "cevik_sanitized"
    flags = "-O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fsanitize-recover=shift-base"
    make(path, name, "CXXFLAGS=" + flags, "LDFLAGS=-fsanitize=address,undefined", "EXTERNAL_MODULE_DIR=" + os.path.join(root, "cevik/test/modules"))
    work = os.path.join(a.out, "tests", "sanitize")
    shutil.rmtree(work, ignore_errors=True)
    env = {**os.environ, "ASAN_OPTIONS": "detect_leaks=0"}  # requests in flight at the end of a run are not freed

    def test(seed):
        return subprocess.run([sys.executable, os.path.join(here, "../test/fuzz.py"), "--original", binary("original_tests"), "--cevik", binary(name),
                               "--traces", a.traces, "--work", os.path.join(work, str(seed)), "--first", str(seed), "--last", str(seed)],
                              capture_output=True, text=True, env=env)

    with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
        runs = list(pool.map(test, range(1, 21)))
    messages = {}
    for path in glob.glob(os.path.join(work, "*", "*", "*.err")):
        for line in open(path, encoding="utf8", errors="replace"):
            if "runtime error" in line or "Sanitizer" in line:
                line = re.sub(r"-\d+$", "-N", line.strip())
                messages[line] = messages.get(line, 0) + 1
    with open(os.path.join(a.out, "sanitize.txt"), "w") as f:
        f.write("".join(r.stdout + r.stderr for r in runs) + "\nmessages of the sanitizers, with the number of runs\n" + "".join(f"{n} {m}\n" for m, n in messages.items()))
    if any(r.returncode for r in runs) or any("spp_dev.cc" not in m or "left shift of negative value" not in m for m in messages):
        problem("the sanitizers or fuzz.py report an error, see", os.path.join(a.out, "sanitize.txt"))


def measure(experiment, runs, n, args=USUAL, group=lambda label: ""):
    """runs: list of (label, binary, configurations). The labels with the same group must have the same output."""
    result = Table("single_core.csv", ["experiment", "trace", "round", "binary", "configs", "warmup_instructions", "simulation_instructions", "cpu_seconds",
                                       "output_digests"], 3)
    for r in range(rounds(n)):
        for t in EVALUATION:
            if result.has(experiment, t, r):
                continue
            order = [(label, name, c) for label, name, configs in rotated(runs, r) for c in configs]
            preload = {name: "" if name.endswith("_O3") else a.preload for _, name, _ in runs}
            before = quiet.rejected
            times = quiet.measure([lambda name=name, c=c: bench.simulate(binary(name), config(c) if c else None, args, [trace(t)], preload[name]) for _, name, c in order])
            rows, digests = [], {}
            for label, name, configs in runs:
                mine = [x for (l, _, _), x in zip(order, times) if l == label]
                digests.setdefault(group(label), set()).add("/".join(x[1] for x in mine))
                rows.append([experiment, t, r, label, len(configs), args[1], args[3], f"{sum(x[0] for x in mine):.3f}", "/".join(x[1] for x in mine)])
            good = all(len(x) == 1 and "EXIT" not in min(x) and "NOJSON" not in min(x) for x in digests.values())
            if not good:
                problem("failed or different output:", experiment, "round", r, t, digests)
            else:
                result.add(rows)
            print(experiment, "round", r, t, "same output" if good else "DIFFERENT OUTPUT", "repeated runs:", quiet.rejected - before, flush=True)


def versions(*names, configs=("d01",)):
    return [(name, name, configs) for name in names]


def multicore():
    result = Table("multicore.csv", ["config_kind", "cores", "mix", "round", "binary", "cpu_seconds", "output_digest"], 4)
    names = ["baseline", "baseline+ABCD", "cevik"]
    for r in range(rounds(3)):
        for cores in (1, 2, 4, 8):
            for number, m in enumerate(mixes(cores)):
                for kind in "mp":
                    if result.has(kind, cores, number, r):
                        continue
                    order = rotated(names, r)
                    times = quiet.measure([lambda name=name: bench.simulate(binary(name), config(f"{kind}{cores}"), USUAL, [*map(trace, m)], a.preload) for name in order])
                    good = len({x[1] for x in times}) == 1 and "EXIT" not in times[0][1] and times[0][1] != "NOJSON"
                    if not good:
                        problem("failed or different output: multicore round", r, cores, number, kind)
                    else:
                        result.add([[kind, cores, number, r, name, f"{seconds:.3f}", d] for name, (seconds, d) in zip(order, times)])
                    print("multicore round", r, cores, number, kind, "same output" if good else "DIFFERENT OUTPUT", flush=True)


COUNTERS = ["ticks_in_idle_updates", "idle_updates", "updates", "ticks_in_calls_without_update", "calls_without_update",
            "ticks_outside_updates_in_cycles_without_progress", "calls_without_update_in_cycles_without_progress", "cycles_without_progress", "cycles",
            "ticks_total", "ticks_per_counter_read"]


def idle():
    out = os.path.join(a.out, "idle")
    env = {"LD_PRELOAD": a.preload} if a.preload else {}

    def counted(name, cfg, traces):
        p = start(binary(name + "/counters"), config(cfg), USUAL, traces, out, env, 7200)
        _, status, usage = os.wait4(p.pid, 0)
        p.returncode = os.waitstatus_to_exitcode(status)
        if p.returncode:
            raise SystemExit(f"{name}/counters failed")
        return usage.ru_utime + usage.ru_stime, re.search(r"\[idle\] (.*)", open(out + ".err").read())[1].split()

    result = Table("idle_updates.csv", ["round", "trace", "binary", "cpu_seconds", "cpu_seconds_with_counters", *COUNTERS], 2)
    for r in range(rounds(5)):
        for t in EVALUATION:
            if result.has(r, t):
                continue
            order, runs = rotated(list(CHAIN), r), []
            for name in order:
                runs += [lambda name=name: bench.simulate(binary(name), config("d01"), USUAL, [trace(t)], a.preload), lambda name=name: counted(name, "d01", [trace(t)])]
            times = quiet.measure(runs)
            result.add([[r, t, name, f"{plain[0]:.3f}", f"{x[0]:.3f}", *x[1]] for name, plain, x in zip(order, times[::2], times[1::2])])
            print("idle round", r, t, flush=True)
    result = Table("idle_updates_8_cores.csv", ["config_kind", "mix", "binary", "cpu_seconds_with_counters", *COUNTERS], 2)
    for kind in "mp":
        for number, m in enumerate(mixes(8)):
            if not result.has(kind, number):
                (seconds, counters), = quiet.measure([lambda: counted("baseline", f"{kind}8", [*map(trace, m)])])
                result.add([[kind, number, "baseline", f"{seconds:.3f}", *counters]])
                print("idle 8 cores", kind, number, flush=True)


LADDER = ["original_O3", "cevik_O3", "original", "baseline_std_containers", "baseline", "cevik"]


def repeat():
    measure("steps_one_config_again", versions(*STEPS, *EARLY_RETURN), 5)
    measure("from_original_again", versions(*LADDER), 5)


STAGES = {
    "platform": describe_platform,
    "build": build,
    "tests": tests,
    "sanitize": sanitize,
    "idle": idle,
    "one": lambda: measure("steps_one_config", versions(*STEPS, *EARLY_RETURN), 10),
    "original": lambda: measure("from_original", versions(*LADDER), 10),
    "sweep": lambda: measure("steps_sweep", versions(*STEPS, *EARLY_RETURN, configs=SWEEP), 3),
    "multicore": multicore,
    "variants": lambda: measure("variants", versions("cevik", "cevik/no_tag_array", "cevik/no_bitmaps", "baseline+AB", "baseline+AB/early_return"), 10),
    "layout": lambda: measure("code_layout", versions(*[name + x for name in CHAIN for x in ("", "/layout1", "/layout2", "/layout3", "/layout4")]), 3),
    "silent": lambda: measure("without_promises", [(f"{b}/{k}", b + "/silent", [c]) for k, c in (("all_promises", "d04"), ("prefetcher_silent", "q1"), ("no_promises", "q2"))
                                                   for b in ("baseline", "cevik")], 10),
    "prefetchers": lambda: measure("expensive_prefetchers", [(f"{b}/{k}", b, [c]) for k, c in (("spp_dev", "a03"), ("va_ampm_lite", "a02")) for b in ("baseline", "cevik")],
                                   10, group=lambda label: label.split("/")[1]),
    "long": lambda: measure("steps_long", versions(*CHAIN), 1, LONG),
    "release": lambda: measure("release_2026_04", versions("release_O3", "release", configs=(None,)) + versions("original_O3", "original", "cevik"), 3,
                               group=lambda label: "release" in label),
    "repeat": repeat,
}
if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("stages", nargs="+", metavar="STAGE", choices=[*STAGES, "all"])
    p.add_argument("--traces", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--rounds-scale", type=float, default=1.0)
    p.add_argument("--jobs", type=int, default=os.cpu_count(), help="processes for the build and the tests")
    p.add_argument("--preload", default="/usr/lib/x86_64-linux-gnu/libtcmalloc_minimal.so", help="memory allocator for the optimized builds, or an empty string")
    a = p.parse_args()
    a.traces, a.out = os.path.abspath(a.traces), os.path.abspath(a.out)
    os.makedirs(a.out, exist_ok=True)
    if a.preload and not os.path.exists(a.preload):
        p.error(f"{a.preload} does not exist. Install tcmalloc (package libgoogle-perftools-dev), or give --preload ''.")
    missing = [t for t in TRACES if not os.path.exists(trace(t))]
    if missing:
        p.error("missing traces: " + ", ".join(missing))
    subprocess.run([sys.executable, os.path.join(here, "configs.py")], check=True, stdout=subprocess.DEVNULL)
    for s in STAGES if "all" in a.stages else a.stages:
        STAGES[s]()
    if problems:
        raise SystemExit(f"{len(problems)} problems:\n" + "\n".join(problems))
