#!/usr/bin/env bash
#
# mayhem/build.sh — builds (1) the sanitized rotor libraries + the libFuzzer harnesses (and their
# -standalone reproducers), and (2) the project's own Catch2 test suite with NORMAL flags.
# Runs in the commit image as `mayhem` in /mayhem; re-runnable and offline (all deps are apt packages).
set -euo pipefail

[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}" ; : "${LIB_FUZZING_ENGINE:=-fsanitize=fuzzer}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${COVERAGE_FLAGS=}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX LIB_FUZZING_ENGINE MAYHEM_JOBS COVERAGE_FLAGS

cd "$SRC"

# libFuzzer coverage instrumentation must be compiled into the project AND the harness objects.
: "${FUZZ_COMPILE_FLAGS:=-fsanitize=fuzzer-no-link}"

# 1) rotor core + thread backend, instrumented with the sanitizers, DWARF 3.
cmake -S . -B mayhem/build-fuzz -G Ninja \
    -DCMAKE_BUILD_TYPE= \
    -DROTOR_BUILD_THREAD=ON \
    -DCMAKE_CXX_FLAGS="-O1 -UNDEBUG $SANITIZER_FLAGS $DEBUG_FLAGS $FUZZ_COMPILE_FLAGS"
cmake --build mayhem/build-fuzz -j"$MAYHEM_JOBS" --target rotor rotor_thread

# 2) harnesses, each linked twice: libFuzzer engine and the run-once standalone driver.
LIBS=(mayhem/build-fuzz/lib/librotor_thread.a mayhem/build-fuzz/lib/librotor.a -lboost_date_time -lboost_regex -lboost_system -lpthread)
INC=(-I"$SRC/include" -I"$SRC/mayhem/build-fuzz/include" -I"$SRC/examples")
CXXF=(-std=c++17 -O1 -DROTOR_STATIC_DEFINE $SANITIZER_FLAGS $DEBUG_FLAGS $FUZZ_COMPILE_FLAGS)

$CC $SANITIZER_FLAGS $DEBUG_FLAGS -c "$STANDALONE_FUZZ_MAIN" -o mayhem/build-fuzz/standalone_main.o
$CXX "${CXXF[@]}" -c mayhem/lsan_off.cc -o mayhem/build-fuzz/lsan_off.o

declare -A EXTRA=([fuzz_sha512]="-lcrypto")
for h in fuzz_actors fuzz_stringifier fuzz_sha512; do
    $CXX "${CXXF[@]}" "${INC[@]}" -c "mayhem/$h.cpp" -o "mayhem/build-fuzz/$h.o"
    $CXX $SANITIZER_FLAGS $DEBUG_FLAGS $LIB_FUZZING_ENGINE "mayhem/build-fuzz/$h.o" mayhem/build-fuzz/lsan_off.o \
        "${LIBS[@]}" ${EXTRA[$h]:-} -o "/mayhem/$h"
    $CXX $SANITIZER_FLAGS $DEBUG_FLAGS "mayhem/build-fuzz/$h.o" mayhem/build-fuzz/lsan_off.o mayhem/build-fuzz/standalone_main.o \
        "${LIBS[@]}" ${EXTRA[$h]:-} -o "/mayhem/$h-standalone"
done

# 3) upstream's Catch2 suite, NORMAL flags (no sanitizers), run by mayhem/test.sh.
cmake -S . -B mayhem/build-tests -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DROTOR_BUILD_TESTS=ON -DROTOR_BUILD_THREAD=ON -DROTOR_BUILD_ASIO=ON \
    -DCMAKE_CXX_FLAGS="$COVERAGE_FLAGS"
cmake --build mayhem/build-tests -j"$MAYHEM_JOBS"
