# Raw measurements

All times are processor times (user and system) in seconds on one core of an Intel Core Ultra 7 270K Plus under Linux in WSL 2. Traces are SPEC CPU 2017 SimPoint traces.

| File | Content |
|---|---|
| `single_core.csv` | Every timed run with one core. `experiment` names the experiment, `configs` is the number of configurations whose times are added (12 in the sweep), `output_digests` are digests of the complete output, one for each configuration. |
| `multicore.csv` | Timed runs with 1, 2, 4, and 8 cores. `config_kind` is `m` (no prefetcher) or `p` (prefetchers). `mix` is one of six random mixes of traces. |
| `idle_updates.csv` | Counts and times of the updates without progress in each version. The times are in ticks of the processor's time-stamp counter and contain the cost of reading it, `ticks_per_counter_read` for each reading. `paper.py` subtracts this cost. A call without update is a call of a unit that sleeps or whose clock is not due. |
| `idle_updates_8_cores.csv` | The same counters for the baseline with 8 cores. |
| `identity.csv` | Comparisons of the output with the original for fixed configurations. The script stores only pairs with the same output. It writes any other pair to `problems.txt` and ends with an error. In our measurements no pair was different, so this file does not exist. |
| `platform.txt` | The machine, the compiler, and the libraries. |
| `identity_counts.csv` | Number of comparisons in the tests with random configurations and test modules. The original finished all 300 random configurations without an error, so none was skipped. |
| `paper.py` | Computes and draws every figure and table with results. |
| `summary.py` | Computes further results that appear only in the text of the paper. |

Names of the binaries: `original` is ChampSim at revision `56f0d18b`, `baseline` is the tuned baseline, `baseline+AB` is the baseline with the steps A and B, and so on. `cevik` contains all five steps. A name that ends in `_O3` is the default build, all others are the optimized build. `/layout1` to `/layout4` are the same code with other link orders.

`/early_return`, `/no_tag_array`, and `/no_bitmaps` are builds with one switch of `inc/build_switches.h` changed. `/silent` contains modules without promises.

`baseline+ABD`, `baseline+ABE`, `baseline+ABCE`, and `baseline+ABDE` are the versions for the other orders of the steps.

`steps_one_config_again` and `from_original_again` repeat two experiments in another session. `steps_one_config_again` contains the ten versions that existed in that session. The paper uses them only to show how much the results differ between sessions. All files were written by `cevik/bench/reproduce.py`.
