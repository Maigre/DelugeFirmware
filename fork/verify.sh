#!/usr/bin/env bash
# fork/verify.sh - the fork's whole check, on dev37: the firmware builds, and upstream's x86 test jobs pass.
#
#   fork/verify.sh [firmware] [plain] [ubsan] [reads]     (default: all four, side by side)
#
#   firmware  ./dbt build release - the file that goes on the card (build/Release/*.bin)
#   plain     upstream CI « Run tests (x86) »: every test, through ctest
#   ubsan     upstream CI « Checked tests (UBSan) »
#   reads     upstream CI « Checked tests (render reads verified) »
#
# Upstream's fourth job, the same specs on ARM under QEMU, is not run: dev37 has no ARM Linux compiler.
# Tools live outside the repo: DELUGE_DBT (upstream's toolchain, fetched by dbt if missing) and DELUGE_M32
# (a gcc-14 that can build 32-bit programs). Logs: build-verify/<job>.log. Exit 0 = every job asked for is green.
set -u
cd "$(dirname "$0")/.." || exit 2
ROOT=$PWD; OUT=$ROOT/build-verify; mkdir -p "$OUT"
DELUGE_DBT=${DELUGE_DBT:-/srv/dev/toolchains/deluge-dbt}
DELUGE_M32=${DELUGE_M32:-/srv/dev/toolchains/gcc14-m32}
# Ubuntu's gcc, upstream's CI compiler, has these on by default; Debian's does not. They decide where a char buffer sits
# on the stack: without them the UBSan job stops on model stacks built in unaligned buffers, and upstream's stays green.
UBUNTU_FLAGS="-fstack-protector-strong -fstack-clash-protection"
JOBS=${JOBS:-$(( ($(nproc) + 3) / 4 ))}               # per job: the four share the machine

firmware() {
    rm -f build/Release/*.bin
    CMAKE_BUILD_PARALLEL_LEVEL=$(( JOBS * 2 )) DBT_TOOLCHAIN_PATH=$DELUGE_DBT DBT_NO_PYTHON_UPGRADE=1 DBT_NO_SYNC=1 \
        ./dbt build --tag-metadata --type dev release || return 1
    ls -l build/Release/*.bin
}

tests() {   # <job> <cmake option or empty> <target...>   no target = build everything, run ctest
    local b=$OUT/$1 opt=$2 tc t; shift 2
    tc=$(echo "$DELUGE_DBT"/toolchain/v"$(cat toolchain/REQUIRED_VERSION)"/linux-x86_64)
    [ -x "$tc/cmake/bin/cmake" ] || { echo "no toolchain at $tc: run \`$0 firmware\` first"; return 1; }
    export PATH=$DELUGE_M32/bin:$tc/cmake/bin:$tc/ninja-build/bin:$PATH CC=gcc-14 CXX=g++-14
    cmake -B "$b" -S tests -G Ninja -DCMAKE_C_FLAGS="$UBUNTU_FLAGS" -DCMAKE_CXX_FLAGS="$UBUNTU_FLAGS" ${opt:+"$opt"} || return 1
    if [ $# -eq 0 ]; then
        cmake --build "$b" -j "$JOBS" && ctest --test-dir "$b" --output-on-failure -j "$JOBS" || return 1
        "$b/32bit_unit_tests/SmallPointerTests" && "$b/32bit_unit_tests/MemoryManagerTests"
    else
        cmake --build "$b" -j "$JOBS" --target "$@" || return 1
        for t in "$@"; do "$(find "$b/unit" -type f -name "$t" -perm -u+x | head -1)" || return 1; done
    fi
}

run() {
    case $1 in
        firmware) firmware ;;
        plain) tests plain "" ;;
        ubsan) tests ubsan -DTESTS_UBSAN=ON UnitTests InstrumentTests ParameterTests ;;
        reads) tests reads -DPARAMETER_TESTS_RESOLVED_VERIFY=ON ParameterTests ;;
        *) echo "unknown job $1"; return 2 ;;
    esac
}

[ $# -gt 0 ] || set -- firmware plain ubsan reads
declare -A PID
for j in "$@"; do ( s=$SECONDS; run "$j"; rc=$?; echo "== $j: exit $rc, $(( SECONDS - s )) s"; exit $rc ) > "$OUT/$j.log" 2>&1 & PID[$j]=$!; done
FAIL=0
for j in "$@"; do
    if wait "${PID[$j]}"; then echo "$j: green - $(tail -1 "$OUT/$j.log")"
    else FAIL=$((FAIL + 1)); echo "$j: RED"; tail -40 "$OUT/$j.log" | sed 's/^/    /'; fi
done
echo "verify: $# job(s), $FAIL failed"
[ $FAIL -eq 0 ]
