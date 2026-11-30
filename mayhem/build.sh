#!/usr/bin/env bash
# mayhem/build.sh — build OpenRAVE's core libraries (sanitized + SanCov), the libFuzzer harnesses,
# their -standalone reproducers, and a normal-flags build of the functional self-test.
# Runs as `mayhem` in /mayhem; offline and re-runnable (all deps are apt packages or the pinned
# rapidjson under /opt/toolchains/deps, see mayhem/Dockerfile).
set -euo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH

: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}" ; : "${LIB_FUZZING_ENGINE:=-fsanitize=fuzzer}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${COVERAGE_FLAGS=}"
: "${SRC:=/mayhem}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX LIB_FUZZING_ENGINE MAYHEM_JOBS COVERAGE_FLAGS SRC

cd "$SRC"

RAPIDJSON_DIR=/opt/toolchains/deps/rapidjson-297637bc0a0f00dc504dbc1a47ebdaa577f8ae19
# Debian ships msgpack-cxx 7 (header-only); upstream asks for msgpack-cxx 6 by CMake config or a
# pkg-config `msgpack` module. mayhem/pkgconfig/msgpack.pc is a header-only shim for the latter.
export PKG_CONFIG_PATH="$SRC/mayhem/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"

# Core libraries only: no python/octave/matlab bindings, viewers, plugins, network (curl) or GPG.
COMMON_OPTS=(
  -Wno-dev
  -DRAPIDJSON_ROOT_DIR="$RAPIDJSON_DIR"
  -DOPT_PYTHON=OFF -DOPT_PYTHON3=OFF -DOPT_OCTAVE=OFF -DOPT_MATLAB=OFF
  -DOPT_QTCOIN_VIEWER=OFF -DOPT_QTOSG_VIEWER=OFF -DOPT_VIDEORECORDING=OFF
  -DOPT_BULLET=OFF -DOPT_ODE_COLLISION=OFF -DOPT_FCL_COLLISION=OFF
  -DOPT_ENCRYPTION=OFF -DOPT_CURL=OFF -DOPT_LOG4CXX=OFF -DOPT_CBINDINGS=OFF
  -DOPT_INSTALL_3DMODELDATA=OFF -DOPT_COLLADA=ON -DOPT_MSGPACK=ON -DOPT_PLUGINS=OFF
  -DOPT_ACCURATEMATH=OFF
)

# 1) Sanitized + coverage-instrumented core (build-fuzz/ is gitignored by upstream's /build*/).
#    Upstream links shared libs with -Wl,--no-undefined, which cannot resolve the sanitizer
#    runtime (it is linked into the final executables); -z undefs re-allows that.
FUZZ_FLAGS="$SANITIZER_FLAGS -fsanitize=fuzzer-no-link -O1 $DEBUG_FLAGS"
cmake -S . -B build-fuzz "${COMMON_OPTS[@]}" -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS="$FUZZ_FLAGS" -DCMAKE_CXX_FLAGS="$FUZZ_FLAGS" \
  -DCMAKE_CXX_FLAGS_DEBUG="-D_DEBUG" -DCMAKE_C_FLAGS_DEBUG="-D_DEBUG" \
  -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,undefs"
cmake --build build-fuzz -j"$MAYHEM_JOBS" --target libopenrave-core

INC=(-I"$SRC/include" -I"$SRC/build-fuzz/include" -I"$SRC/src/libopenrave-core" -I"$RAPIDJSON_DIR/include")
CORE_SO=$(ls "$SRC"/build-fuzz/src/libopenrave-core/libopenrave*-core.so | head -1)
BASE_SO=$(ls "$SRC"/build-fuzz/src/libopenrave/libopenrave*.so | grep -v core | head -1)
LIBS=(-Wl,-rpath,"$SRC/build-fuzz/src/libopenrave-core:$SRC/build-fuzz/src/libopenrave"
      "$CORE_SO" "$BASE_SO" -lboost_filesystem -lboost_thread -lpthread)

$CXX $SANITIZER_FLAGS $DEBUG_FLAGS -c "$SRC/mayhem/lsan_off.cc" -o "$SRC/build-fuzz/lsan_off.o"
$CC $SANITIZER_FLAGS $DEBUG_FLAGS -c "$STANDALONE_FUZZ_MAIN" -o "$SRC/build-fuzz/standalone_main.o"

# 2) One fuzzer + one -standalone reproducer per harness mode.
TARGETS="load_json load_msgpack load_collada load_xml read_kinbody read_robot trajectory stream_readers"
for t in $TARGETS; do
  mode="FUZZ_$(echo "$t" | tr '[:lower:]' '[:upper:]')"
  $CXX $SANITIZER_FLAGS $DEBUG_FLAGS -O1 -std=c++17 -D"$mode" "${INC[@]}" \
    -c "$SRC/mayhem/harnesses/fuzz_openrave.cpp" -o "$SRC/build-fuzz/fuzz_$t.o"
  $CXX $SANITIZER_FLAGS $DEBUG_FLAGS $LIB_FUZZING_ENGINE "$SRC/build-fuzz/fuzz_$t.o" \
    "$SRC/build-fuzz/lsan_off.o" "${LIBS[@]}" -o "$SRC/fuzz_$t"
  $CXX $SANITIZER_FLAGS $DEBUG_FLAGS "$SRC/build-fuzz/fuzz_$t.o" "$SRC/build-fuzz/standalone_main.o" \
    "$SRC/build-fuzz/lsan_off.o" "${LIBS[@]}" -o "$SRC/fuzz_$t-standalone"
done

# 3) Functional self-test against a normal-flags build of the same libraries.
cmake -S . -B build-test "${COMMON_OPTS[@]}" -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_C_FLAGS="$COVERAGE_FLAGS" -DCMAKE_CXX_FLAGS="$COVERAGE_FLAGS"
cmake --build build-test -j"$MAYHEM_JOBS" --target libopenrave-core
TCORE_SO=$(ls "$SRC"/build-test/src/libopenrave-core/libopenrave*-core.so | head -1)
TBASE_SO=$(ls "$SRC"/build-test/src/libopenrave/libopenrave*.so | grep -v core | head -1)
$CXX -O1 -g -std=c++17 $COVERAGE_FLAGS -I"$SRC/include" -I"$SRC/build-test/include" -I"$SRC/src/libopenrave-core" \
  -I"$RAPIDJSON_DIR/include" "$SRC/mayhem/tests/openrave_selftest.cpp" \
  -Wl,-rpath,"$SRC/build-test/src/libopenrave-core:$SRC/build-test/src/libopenrave" \
  "$TCORE_SO" "$TBASE_SO" -lboost_filesystem -lboost_thread -lpthread -o "$SRC/build-test/openrave_selftest"
