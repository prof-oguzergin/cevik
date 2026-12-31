#!/usr/bin/env python3
"""Write the configurations of the paper into cevik/bench/configs. The base is champsim_config.json without a prefetcher in the L2 cache."""
import copy
import json
import os

here = os.path.dirname(os.path.abspath(__file__))
base = json.load(open(os.path.join(here, "../../champsim_config.json")))
base.pop("_description", None)
base["L2C"]["prefetcher"] = "no"
configs = {}


def add(name, **changes):
    c = copy.deepcopy(base)
    for key, value in changes.items():
        part, _, option = key.partition("__")
        (c["ooo_cpu"][0] if part == "cpu" else c[part])[option] = value
    configs[name] = c


# the sweep of twelve configurations; d01 is the base
add("d01")
add("d02", L1D__prefetcher="ip_stride")
add("d03", L1D__prefetcher="next_line")
add("d04", L2C__prefetcher="ip_stride")
add("d05", L2C__prefetcher="next_line")
add("d06", L1D__prefetcher="ip_stride", L2C__prefetcher="next_line")
add("d07", LLC__replacement="srrip")
add("d08", LLC__replacement="drrip")
add("d09", LLC__replacement="ship")
add("d10", cpu__rob_size=512, cpu__lq_size=192, cpu__sq_size=114, cpu__scheduler_size=205, cpu__register_file_size=300)
add("d11", L2C__sets=2048, LLC__sets=4096)
add("d12", physical_memory__data_rate=6400, physical_memory__channels=2)
# prefetchers with expensive functions
add("a01", L2C__prefetcher="spp_dev")
add("a02", L2C__prefetcher="va_ampm_lite")
# with 32 MSHRs, as in a01, spp_dev accesses memory outside an array, and its output depends on the memory allocator
add("a03", L2C__prefetcher="spp_dev", L2C__mshr_size=64)
# d04 with copies of the modules that make no promises (reproduce.py creates them): q1 the prefetcher, q2 also the replacement and the branch predictor
add("q1", L2C__prefetcher="ip_stride_silent")
add("q2", L2C__prefetcher="ip_stride_silent", cpu__branch_predictor="hashed_perceptron_silent",
    **{name + "__replacement": "lru_silent" for name in ("L1I", "L1D", "L2C", "LLC", "ITLB", "DTLB", "STLB")})
# 1 to 8 cores: m has no prefetcher, p has prefetchers in L1D and L2 and SRRIP in the LLC
for cores in (1, 2, 4, 8):
    for kind in "mp":
        c = copy.deepcopy(base)
        c["num_cores"] = cores
        c["ooo_cpu"] = [dict(base["ooo_cpu"][0]) for _ in range(cores)]
        c["LLC"]["sets"] = 2048 * cores
        c["physical_memory"]["channels"] = max(1, cores // 2)
        if kind == "p":
            c["L1D"]["prefetcher"], c["L2C"]["prefetcher"], c["LLC"]["replacement"] = "ip_stride", "next_line", "srrip"
        configs[f"{kind}{cores}"] = c

os.makedirs(os.path.join(here, "configs"), exist_ok=True)
for name, c in configs.items():
    with open(os.path.join(here, "configs", name + ".json"), "w") as f:
        json.dump(c, f, indent=1)
        f.write("\n")
print(*configs)
