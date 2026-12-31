#!/bin/bash
# Build bin/champsim-optimized with -O3, -march=native, link-time optimization and profile-guided optimization, as in the paper.
#
#   cevik/bench/build_optimized.sh TRACE...
#
# TREE=DIR builds another source tree. DEFINES='-DNAME=VALUE...' sets switches of inc/build_switches.h.
# The training runs use the given traces with the configurations d01 and d06. Do not measure with the same traces.
# -ffp-contract=off and -frounding-math keep the floating-point results of the default build.
set -e
[ $# -gt 0 ] || { grep '^#' "$0" | cut -c3-; exit 1; }
configs=$(cd "$(dirname "$0")" && pwd)/configs
traces=()
for trace in "$@"; do traces+=("$(realpath "$trace")"); done
cd "${TREE:-$(dirname "$0")/../..}"
jobs=${JOBS:-$(nproc)}
out=$PWD/.optimized
flags="-O3 -march=native -ffp-contract=off -frounding-math -flto=1 $DEFINES"
rm -rf "${out:?}"
mkdir -p "$out" bin

build() { make -j"$jobs" OBJ_ROOT=.optimized/obj BIN_ROOT=.optimized/bin CXXFLAGS="$flags $1" LDFLAGS="$flags $1" > "$out/$2.log" 2>&1 || { tail -20 "$out/$2.log"; exit 1; }; }

build "-fprofile-generate=$out/profile -fprofile-update=single" generate
for trace in "${traces[@]}"; do
  for config in d01 d06; do
    .optimized/bin/champsim --config "$configs/$config.json" -w 200000 -i 600000 "$trace" > /dev/null
  done
done
rm -rf "${out:?}/obj" "${out:?}/bin" # the second build must use the same object paths, because the profile files are named after them
build "-fprofile-use=$out/profile -fprofile-correction -Wno-missing-profile" use
cp .optimized/bin/champsim bin/champsim-optimized
echo "bin/champsim-optimized is ready"
