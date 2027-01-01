# Cevik: ChampSim with identical output in less time

Cevik (Turkish *çevik*, "agile", pronounced *cheh-VICK*) is a faster version of [ChampSim](https://github.com/ChampSim/ChampSim). It simulates the same processor and prints the same output, byte for byte. It accepts the same configuration files, traces, and modules.

Cevik is based on revision `56f0d18b` of the ChampSim branch `develop`. The paper [*Çevik: A Faster ChampSim with Byte-for-Byte Identical Output*](https://arxiv.org/abs/2612.50289) (Oğuz Ergin) describes the changes and measures each of them.

With the default build and one core, Cevik simulates about 3.1 million instructions per second, and the original about 0.23 million (geometric mean over nine SPEC CPU 2017 traces, one configuration, processor of our test machine). The gain depends on the trace, the configuration, and the modules.

## Build and run

Cevik is built and used like ChampSim:

```
git submodule update --init
vcpkg/bootstrap-vcpkg.sh
vcpkg/vcpkg install
make -j$(nproc)
bin/champsim --config cevik/bench/configs/d01.json -w 500000 -i 2000000 TRACE
```

For the fastest binary, use the optimized build of the paper. It needs one or more traces for the training runs:

```
python3 cevik/bench/configs.py
cevik/bench/build_optimized.sh TRAINING_TRACE...
LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libtcmalloc_minimal.so bin/champsim-optimized --config ...
```

The memory allocator tcmalloc is optional. `-march=native` makes the binary specific to your processor.

## Your own modules

A module that was written for this revision of ChampSim works without a change. By default, Cevik calls it as often as the original does.

A module can make a promise to gain speed. Each promise is one function that returns `true`:

| Module | Function | Meaning of `true` |
|---|---|---|
| Prefetcher | `prefetcher_cycle_is_idle()` | `prefetcher_cycle_operate()` has no work until the cache next calls another function of this module. |
| Replacement policy | `replacement_keeps_blocks()` | `find_victim()` never writes to the blocks of the set. |
| Branch predictor | `predicts_branches_only()` | `predict_branch()` changes no state that a later call uses if the instruction is not a branch, so the core calls it only for branches. A listener that you wrote sees no prediction in the field `branch_prediction` of the other instructions. |

A prefetcher whose `prefetcher_cycle_operate()` is empty can always return `true`:

```cpp
bool prefetcher_cycle_is_idle() const override { return true; }
```

A prefetcher with a queue returns `true` while the queue is empty. A prefetcher that plans to act at a certain time must return `false` while such a time is pending. Cevik asks a prefetcher again during the run. It asks a replacement policy and a branch predictor only once, when they are built.

If you are not sure, make no promise. The output is then correct, and the simulation is only slower.

### A known error in `spp_dev`

The prefetcher `spp_dev` of ChampSim accesses memory outside an array if the cache has few MSHRs. We saw it with 32 MSHRs in the L2 cache, and not with 64. The output of ChampSim and of Cevik can then depend on the compiler and the memory allocator, and two runs of the same binary can differ. Cevik keeps the module unchanged, so that its output can be compared with the original. A correction is in ChampSim pull request 737. Use at least 64 MSHRs when you compare outputs with this prefetcher.

### Check a promise: the shadow mode

```
CHAMPSIM_SHADOW=1 bin/champsim --config ... TRACE
```

In shadow mode, a unit that would sleep is updated anyway. If the update has work to do, the simulator prints a line that starts with `[shadow]` on stderr. The output does not depend on any decision to sleep. Run each new module with a short trace, once in this mode and once normally, and compare the two outputs. The simulator reports work of the unit that it would have missed. It cannot see the internal state of a module. If `prefetcher_cycle_operate()` changes only variables of the prefetcher itself, for example a counter of cycles, a wrong promise gives no message. The two outputs differ in this case, and the output in shadow mode is the correct one.

The shadow mode does not check the promise of a branch predictor. For this one, compare the output with and without the promise.

A class that is derived from another module inherits its promises. Check that they still hold, or override the function and return `false`.

### Two rules

- Do not write to a cache block through a pointer from which you removed `const`.
- Do not write to the queues of a channel directly. Use the functions of the channel, because they wake the unit that reads the queue.

The original ChampSim modules follow both rules.

### What a module cannot use

Some internal parts of the simulator changed. A module that uses the documented functions does not notice this. The following uses need a change:

- code that reads the internal queues of the core by name, because the core now keeps all instructions in one ring
- code that walks over the lists `MSHR` and `inflight_fills` of a cache, because their entries are now in two arrays (`size()` and `empty()` still work)
- code that names `std::deque` as the type of a channel queue, or `std::vector` as the type of the array of cache blocks
- a user-written type of channel

A cache can have at most 64 units above it, and the load queue and the store queue at most 65,534 entries each. The simulator checks the first limit but not the second.

## The steps

Each step of the paper is one commit, so that you can read, build, and measure it alone:

| Commit | Content |
|---|---|
| Baseline | Simple improvements: queues without memory allocation, faster trace reader, DRAM controller that searches only after a change, direct calls |
| Step A | Smaller messages between the units |
| Step B | Cache: queues that do not move entries, separate tag array |
| Step C | Core: one ring for all instructions from fetch to retirement |
| Step D | Core: load and store queues with lists and bitmaps instead of searches |
| Step E | Units without work sleep until an event wakes them |

The version of each step is the one that the paper measures. The code for sleeping is already present in the earlier commits, but switched off. The commit of step E switches it on.

Four switches in `inc/build_switches.h` change one part at compile time. `CHAMPSIM_SLEEP`, `CHAMPSIM_TAG_ARRAY`, and `CHAMPSIM_BITMAPS` undo a part of the design. `CHAMPSIM_EARLY_RETURN` makes units with empty queues return at once in a version that does not sleep. No switch changes the output.

## Check that the output is identical

Build the original ChampSim (revision `56f0d18b`) and Cevik with the test modules:

```
# in both trees
mkdir -p .csconfig/external
make EXTERNAL_MODULE_DIR=/path/to/cevik/test/modules
```

Then compare them:

```
python3 cevik/test/compare.py  --original BIN --cevik BIN --configs FILE... --traces FILE...
python3 cevik/test/fuzz.py     --original BIN --cevik BIN --traces DIRECTORY --first 1 --last 100
python3 cevik/test/promises.py --original BIN --cevik BIN --traces FILE...
```

`compare.py` uses your configurations and traces. `fuzz.py` draws random configurations with 1 to 4 cores and random modules. `promises.py` checks that the shadow mode finds wrong promises. All of them compare the complete text and JSON output. Only the wall-clock time in the text is removed.

The unit tests of ChampSim run with `make test`. Fourteen of the 102 test files access queues that no longer exist. They are in `test/cpp/original_only` and are not compiled. One test of the DRAM controller writes directly to its queue and is adapted.

## Measure the speed

```
python3 cevik/bench/run.py --binaries original=BIN cevik=BIN --configs cevik/bench/configs/d*.json --traces FILE... --rounds 3 --csv out.csv
```

The script waits until the machine is quiet, runs all binaries on the same core, and repeats a run that another program disturbed. It needs six processors that are not in use. On a smaller machine, set the environment variable `FREE_CORES` to a smaller value. `cevik/bench/idle_counter.py` adds the counters for updates without progress to a copy of the source.

## Reproduce the paper

**What you need.** Linux on an x86-64 processor, GCC, Python 3.9 or later, `git`, `xz`, and tcmalloc (package `libgoogle-perftools-dev`). ChampSim installs its libraries with vcpkg.

**Artifacts.** This repository contains the simulator in all versions that the paper measures, the test modules, the scripts, and the raw measurements. The paper was measured with this code and these scripts. The traces are not included. They are SPEC CPU 2017 traces from the set that is commonly used with ChampSim, and the README of ChampSim says where such traces are available. `cevik/bench/traces.txt` lists their names, sizes, and SHA-256 digests. Put the files into one directory. `fuzz.py` draws from all files in this directory that end in `trace.xz`. Our directory contained more traces than the list, so other random runs are drawn if yours contains only the listed ones. Their outputs must be identical too.

**From our measurements.** This takes a few seconds. It needs Python 3.9 or later, numpy for the confidence intervals, and matplotlib for the plots:

```
cevik/results/paper.py                        # all figures and tables with results
cevik/results/paper.py figure7 --plots DIR    # one figure, also drawn
cevik/results/summary.py                      # the results that appear only in the text
```

**With new measurements.** Clone the repository with all tags, install the libraries with vcpkg as described above, and run the stages. If the tag `2026-04` is missing, get it with `git fetch https://github.com/ChampSim/ChampSim.git tag 2026-04`.

```
cevik/bench/reproduce.py --traces TRACES --out OUT all
cevik/results/paper.py --data OUT
cevik/results/summary.py --data OUT
```

You can also name single stages. `platform` checks the traces and describes the machine, `build` builds all versions, and the others measure. A stage that was interrupted continues where it stopped, and a comparison that failed is repeated. `summary.py` needs the results of all stages. If several users measure on one machine, set `MEASURE_LOCK` to the path of a common lock file. The script ends with an error if two outputs that must be identical are different.

| Result | Stages to run after `build` | Command | Time |
|---|---|---|---|
| Table 2, identical output | `tests` | `paper.py table2` | 2 hours with two processes |
| Section 5, memory checks | `sanitize` | none, see `OUT/sanitize.txt` | 10 minutes |
| Figure 2, idle updates; costs of idle updates in Section 7.2 | `idle` | `paper.py figure2`, `summary.py` | 25 minutes |
| Table 4, from the original to Cevik | `one original` | `paper.py table4` | 1 hour |
| Figure 6, each trace | `sweep` | `paper.py figure6` | 1.5 hours |
| Figure 7, each step | `one sweep` | `paper.py figure7` | (as above) |
| Table 5 and Figure 8, six orders | `sweep` | `paper.py table5 figure8` | (as above) |
| Figure 9, 1 to 8 cores | `multicore` | `paper.py figure9` | 1.5 hours |
| Section 7.2, one change undone and five code layouts | `variants layout` | `summary.py` | 25 minutes |
| Section 7.5, modules without promises, complex prefetchers, longer runs | `silent prefetchers long` | `summary.py` | 1.5 hours |
| Section 7.1, release 2026-04 | `release` | `summary.py` | 20 minutes |
| Section 6.3, second session | `repeat` | `summary.py` | 40 minutes |

The other figures and tables of the paper show the design, the steps, and the configuration. They contain no measurements.

The times are those of our machine, without the time in which the script waits for a quiet machine. `build` takes about 50 minutes with two processes. The build and the tests use as many processes as `--jobs` says, and the measurements use one. `--rounds-scale 0.3` makes a shorter trial with fewer rounds. The output directory takes about 1 GB of disk space, and a simulation takes at most 1 GB of memory.

| Tag | Version |
|---|---|
| `original` | ChampSim at revision `56f0d18b` |
| `baseline-std-containers` | The baseline with `std::deque` |
| `step-0-baseline`, `step-A`, `step-B`, `step-C`, `step-D`, `step-E` | The baseline and the version after each step |
| `order-ABD`, `order-ABE`, `order-ABCE`, `order-ABDE` | The versions for the other orders of steps C, D, and E |
| `2026-04` | The release of ChampSim that Section 7.1 measures |

**Environment.** The paper uses Ubuntu 24.04 in WSL 2, GCC 13.3, and tcmalloc (package `libgoogle-perftools-dev`) on an Intel Core Ultra 7 270K Plus. ChampSim installs its libraries with vcpkg.

**What to expect.** The outputs of all versions must be identical to each other on every machine. The only exception that we know is `spp_dev` with few MSHRs (see above). The speedups depend on the processor and the compiler, so they will differ somewhat from those of the paper.

The README in `cevik/results` describes the files with the raw measurements.

## Cite

If you use Cevik, please cite this paper together with the ChampSim paper, which is given in the [README](README.md):

```bibtex
@misc{ergin2026cevik,
  author        = {O{\u{g}}uz Ergin},
  title         = {{\c{C}}evik: A Faster {ChampSim} with Byte-for-Byte Identical Output},
  year          = {2026},
  eprint        = {2612.50289},
  archivePrefix = {arXiv},
  primaryClass  = {cs.AR},
  doi           = {10.48550/arXiv.2612.50289}
}
```

## Problems and questions

Please open an issue in this repository, not in the ChampSim repository. The most useful report contains the configuration file, the name of the trace, and the first line in which the two outputs differ.

## License

Cevik has the license of ChampSim (Apache 2.0, see `LICENSE`). Files that differ from the original have a note after the license header.
