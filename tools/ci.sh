#!/bin/sh
#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# One step of CI, on Debian 13 as the nodes have it. Dannan and Dagda come from their public repositories at the tags
# Fintan pins (DANNAN_TAG, DAGDA_TAG), built and installed into one prefix, library only, under the same compiler and
# sanitizer as the step: DANNAN_SANITIZE, Dannan's one switch, which Dagda and Fintan honour by the same name. Lugh's
# client comes the same way at LUGH_TAG, the one the packages build against, and every step but coverage builds the
# Lugh plugin, so each gate compiles and tests what the packages ship (the coordinator's ruling, 2027-01-01).
# Modelled on Anghammarad's and Dagda's tools/ci.sh.
#
#   tools/ci.sh check     the header block on every source file, and clang-format
#   tools/ci.sh stack     Dannan and Dagda only, Release, into build-ci/stack (for CodeQL)
#   tools/ci.sh release   GCC Release, warnings as errors, the whole suite, then the installed package's consumer
#   tools/ci.sh asan      GCC with ASan and UBSan, the stack under it too, the whole suite
#   tools/ci.sh tsan      clang with TSan, the stack under it too, the whole suite
#   tools/ci.sh coverage  GCC Debug with --coverage, the whole suite, lcov over fintan/ less its tests and fuzz
#                         targets, to build-ci/coverage.info
#
# CC and CXX choose the compiler of release, asan and coverage; JOBS the parallelism. The gates of record run on the
# build cluster under a claim, at nice 19 (CLAUDE.md). `release` is GCC, as Debian's packages are built, and it is a
# gate of every merge to develop, not of a release only: from 2026-12-14 to 2027-01-01 no gate built with GCC, and 19
# -Werror faults gathered unseen (the coordinator's ruling, 2027-01-01).
set -eu

STEP=${1:?usage: tools/ci.sh check|stack|release|asan|tsan|coverage}
DANNAN_TAG=${DANNAN_TAG:-0.14.2}
DAGDA_TAG=${DAGDA_TAG:-0.8.6}
LUGH_TAG=${LUGH_TAG:-0.8.1}
JOBS=${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu)}
ROOT=$(pwd)
WORK=$ROOT/build-ci
PREFIX=$WORK/stack

stack() { # build type, then extra cmake arguments: Dannan, then Dagda on it, into $PREFIX
  type=$1
  shift
  rm -rf "$WORK/dannan-src" "$WORK/dannan-build" "$WORK/dagda-src" "$WORK/dagda-build" "$WORK/lugh-src" \
    "$WORK/lugh-build" "$PREFIX"
  git clone --quiet --depth 1 --branch "$DANNAN_TAG" https://github.com/tomdionysus/dannan.git "$WORK/dannan-src"
  # The stack's Boost, the version that Dannan pins, by Dannan's own step: installed unless it is already
  # (dannan-boost<major.minor>-dev, under /opt/dannan; root or sudo).
  "$WORK/dannan-src/tools/ci.sh" boost
  cmake -S "$WORK/dannan-src" -B "$WORK/dannan-build" -G Ninja -DCMAKE_BUILD_TYPE="$type" \
    -DDANNAN_BUILD_TESTING=OFF -DDANNAN_BUILD_TOOLS=OFF -DCMAKE_INSTALL_PREFIX="$PREFIX" "$@"
  cmake --build "$WORK/dannan-build" -j "$JOBS"
  cmake --install "$WORK/dannan-build"
  git clone --quiet --depth 1 --branch "$DAGDA_TAG" https://github.com/tomdionysus/dagda.git "$WORK/dagda-src"
  cmake -S "$WORK/dagda-src" -B "$WORK/dagda-build" -G Ninja -DCMAKE_BUILD_TYPE="$type" \
    -DDAGDA_BUILD_TESTING=OFF -DCMAKE_PREFIX_PATH="$PREFIX" -DCMAKE_INSTALL_PREFIX="$PREFIX" "$@"
  cmake --build "$WORK/dagda-build" -j "$JOBS"
  cmake --install "$WORK/dagda-build"
}

lugh() { # build type, then extra cmake arguments: lugh_client alone, on the Dannan in $PREFIX, into $PREFIX
  type=$1
  shift
  git clone --quiet --depth 1 --branch "$LUGH_TAG" https://github.com/tomdionysus/lugh.git "$WORK/lugh-src"
  # Not LUGH_SANITIZE: it builds its own Dannan and then installs no client. The sanitizer is given as flags instead.
  cmake -S "$WORK/lugh-src" -B "$WORK/lugh-build" -G Ninja -DCMAKE_BUILD_TYPE="$type" -DLUGH_BUILD_NODE=OFF \
    -DCMAKE_PREFIX_PATH="$PREFIX" -DCMAKE_INSTALL_PREFIX="$PREFIX" "$@"
  cmake --build "$WORK/lugh-build" -j "$JOBS"
  cmake --install "$WORK/lugh-build"
}

fintan() { # build type, then extra cmake arguments; warnings are errors unless an argument says otherwise
  type=$1
  shift
  cmake -S "$ROOT" -B "$WORK/fintan" -G Ninja -DCMAKE_BUILD_TYPE="$type" -DFINTAN_BUILD_TESTING=ON \
    -DFINTAN_WARNINGS_AS_ERRORS=ON -DCMAKE_PREFIX_PATH="$PREFIX" -DCMAKE_INSTALL_PREFIX="$WORK/package/prefix" "$@"
  cmake --build "$WORK/fintan" -j "$JOBS"
}

package() { # install the build, then build and run a host of the installed package against it
  version=$(sed -n 's/^project(fintan VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")
  rm -rf "$WORK/package"
  cmake --install "$WORK/fintan"
  cmake -S "$ROOT/test/package" -B "$WORK/package/consumer" -G Ninja -DCMAKE_PREFIX_PATH="$WORK/package/prefix;$PREFIX" \
    -DFINTAN_EXPECTED_VERSION="$version"
  cmake --build "$WORK/package/consumer"
  libs="$WORK/package/prefix/lib:$WORK/package/prefix/lib64:$PREFIX/lib:$PREFIX/lib64"
  LD_LIBRARY_PATH="$libs" "$WORK/package/consumer/consumer" "$version"
}

instrumented() { # a sanitizer's symbol prefix: the stack libraries, Lugh's client and the plugin must carry it
  dannan=$(find "$PREFIX" -name "libdannan.so.*" -type f | sort | sed -n 1p)
  dagda=$(find "$PREFIX" -name "libdagda.so.*" -type f | sort | sed -n 1p)
  client=$(find "$PREFIX" -name "liblugh_client.a" -type f | sort | sed -n 1p)
  plugin=$(find "$WORK/fintan" -name "fintand_auth_lugh.so" -type f | sort | sed -n 1p)
  for lib in "$dannan" "$dagda" "$client" "$plugin"; do
    [ -n "$lib" ] || { echo "missing: libdannan.so, libdagda.so, liblugh_client.a or the plugin" >&2; exit 1; }
    # A static archive has no dynamic table: its objects' own symbols are read.
    case "$lib" in *.a) table="" ;; *) table=-D ;; esac
    count=$(nm $table "$lib" 2>/dev/null | grep -c "$1" || true)
    echo "$lib: $count $1 symbols"
    [ "$count" -gt 0 ] || { echo "not instrumented: $lib" >&2; exit 1; }
  done
}

suite() { # an env prefix and the command, run in the build tree
  (cd "$WORK/fintan" && "$@")
}

mkdir -p "$WORK"
case "$STEP" in
  check)
    status=0
    # Tracked files and new ones not ignored, as the tree holds them. Without its .git the tree lists nothing, and
    # nothing checked must not pass.
    listed() { git ls-files --cached --others --exclude-standard "$@" | while read -r file; do if [ -f "$file" ]; then echo "$file"; fi; done; }
    files=$(listed '*.h' '*.cpp' '*.h.in' '*.cmake.in' '*CMakeLists.txt' '*.sh')
    sources=$(listed '*.h' '*.cpp')
    [ -n "$sources" ] || { echo "git lists no source file here: nothing to check" >&2; exit 1; }
    for file in $files; do
      if ! head -n 7 "$file" | grep -q 'Fintan - The Full-Text Index'; then
        echo "no header block: $file"
        status=1
      fi
    done
    echo "$sources" | xargs clang-format --dry-run --Werror || status=1
    echo "checked $(echo "$files" | wc -l | tr -d ' ') files for their header block, $(echo "$sources" | wc -l | tr -d ' ') sources for their format"
    exit $status
    ;;
  stack)
    # The stack alone, for CodeQL, which traces only Fintan's own build after it.
    stack Release
    ;;
  release)
    stack Release
    lugh Release
    fintan Release -DFINTAN_BUILD_AUTH_LUGH=ON
    suite ./fintan_tests
    package
    ;;
  asan)
    # Every library a sanitizer build links is built with that sanitizer, or only Fintan's own code is checked.
    stack RelWithDebInfo -DDANNAN_SANITIZE=address
    # LUGH_HARDEN off: it adds _FORTIFY_SOURCE, which LUGH_SANITIZE would have left out, the sanitizer's checks replacing it.
    # GCC 14 under ASan warns that boost::json::storage_ptr::release() writes through a null pointer; it runs only while
    # the pointer is shared, and the constructor that marks it so requires one not null: -Wstringop-overflow, a warning.
    lugh RelWithDebInfo -DLUGH_HARDEN=OFF \
      "-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer -Wno-error=stringop-overflow"
    # GCC 14's std::regex raises -Wmaybe-uninitialized under the sanitizers, so warnings are not errors here.
    fintan RelWithDebInfo -DFINTAN_WARNINGS_AS_ERRORS=OFF -DDANNAN_SANITIZE=address -DFINTAN_BUILD_AUTH_LUGH=ON
    instrumented __asan_
    suite env ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 ./fintan_tests
    ;;
  tsan)
    clang="-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++"
    # shellcheck disable=SC2086
    stack RelWithDebInfo $clang -DDANNAN_SANITIZE=thread
    # shellcheck disable=SC2086
    lugh RelWithDebInfo $clang -DLUGH_HARDEN=OFF -DCMAKE_CXX_FLAGS=-fsanitize=thread
    # shellcheck disable=SC2086
    fintan RelWithDebInfo $clang -DDANNAN_SANITIZE=thread -DFINTAN_BUILD_AUTH_LUGH=ON
    instrumented __tsan_
    # Dannan's suppressions, the stack's one list (proven false positives, each with its reason).
    supp="$WORK/dannan-src/dannan/test/tsan-suppressions.txt"
    suite env TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1:suppressions=$supp" ./fintan_tests
    ;;
  coverage)
    # Measured over the library's code, not its tests, fuzz targets or fixtures.
    stack Release
    fintan Debug -DFINTAN_WARNINGS_AS_ERRORS=OFF -DCMAKE_CXX_FLAGS=--coverage -DCMAKE_EXE_LINKER_FLAGS=--coverage -DCMAKE_SHARED_LINKER_FLAGS=--coverage
    find "$WORK/fintan" -name '*.gcda' -delete
    suite ./fintan_tests
    ignore=inconsistent,inconsistent,mismatch,negative,unused
    lcov --quiet --capture --directory "$WORK/fintan" --ignore-errors "$ignore" --output-file "$WORK/all.info"
    lcov --quiet --extract "$WORK/all.info" "$ROOT/fintan/*" --ignore-errors "$ignore" --output-file "$WORK/ours.info"
    lcov --quiet --remove "$WORK/ours.info" "$ROOT/fintan/test/*" "$ROOT/fintan/fuzz/*" --ignore-errors "$ignore" \
      --output-file "$WORK/coverage.info"
    rm "$WORK/all.info" "$WORK/ours.info"
    lcov --summary "$WORK/coverage.info" --ignore-errors "$ignore"
    ;;
  *)
    echo "unknown step: $STEP" >&2
    exit 2
    ;;
esac
