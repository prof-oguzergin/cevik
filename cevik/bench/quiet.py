"""Take measurements only while the machine is quiet. The rules do not look at the result and are the same for every binary.

Before a run: in two seconds of observation, at least FREE_CORES cores' worth of capacity and one core with at least FREE_SHARE idle time.
After a run:  the elapsed time may exceed the processor time by at most 5% + 0.1 s. Otherwise another program used the core, and the run is repeated.
Runs that are compared with each other use the same core. If this core stays busy for ten minutes, all of them start again on another core.

MEASURE_LOCK can name a file. It is locked during the runs, so that several measuring programs on one machine take turns.
"""
import contextlib
import fcntl
import os
import time

ALL = os.sched_getaffinity(0)
FREE_CORES = float(os.environ.get("FREE_CORES", "6"))
FREE_SHARE = float(os.environ.get("FREE_SHARE", ".95"))
LOCK = os.environ.get("MEASURE_LOCK", "")
rejected = 0  # number of runs that were repeated


@contextlib.contextmanager
def _turn():
    if not LOCK:
        yield
        return
    with open(LOCK, "a") as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        yield


def _counters():
    lines = [l.split() for l in open("/proc/stat") if l.startswith("cpu") and l[3] != " "]
    return {int(l[0][3:]): (int(l[4]) + int(l[5]), sum(map(int, l[1:9]))) for l in lines}


def _idle_share(seconds=2.0):
    a = _counters()
    time.sleep(seconds)
    b = _counters()
    return {c: (b[c][0] - a[c][0]) / max(1, b[c][1] - a[c][1]) for c in ALL}


def _wait(core=None, limit=None):
    """Wait for a quiet moment. Return the most idle core, or the given core, or None after the time limit in seconds."""
    begin = time.time()
    while limit is None or time.time() - begin < limit:
        share = _idle_share()
        best = max(share, key=share.get) if core is None else core
        if share[best] >= FREE_SHARE and sum(share.values()) >= FREE_CORES:
            return best
        time.sleep(20 if limit is None else 2)
    return None


def measure(runs):
    """Call the functions in the list runs one after the other on the same core. Each returns (processor seconds, ...). Return the list of results."""
    global rejected
    while True:
        with _turn():
            os.sched_setaffinity(0, ALL)
            core = _wait()
            os.sched_setaffinity(0, {core})  # also for the simulations that this process starts
            results = []
            while len(results) < len(runs):
                begin = time.time()
                result = runs[len(results)]()
                if time.time() - begin <= 1.05 * result[0] + 0.1:
                    results.append(result)
                    continue
                rejected += 1
                if _wait(core, 600) is None:
                    break
            else:
                return results
