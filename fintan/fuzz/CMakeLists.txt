#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# Fuzz targets, one per parser of untrusted bytes, registered with Dannan's harness (dannan::testing). Every target is
# compiled into the test binary's smoke test, which runs on each gate; with FINTAN_BUILD_FUZZING, each file also builds
# as its own binary: a libFuzzer fuzzer where the compiler has libFuzzer, otherwise a replay driver over files.
set(FINTAN_FUZZ_TARGETS manifest record schema segment)

if(FINTAN_BUILD_TESTING)
  add_library(fintan_fuzz_targets OBJECT)
  foreach(target ${FINTAN_FUZZ_TARGETS})
    target_sources(fintan_fuzz_targets PRIVATE ${target}_fuzz.cpp)
  endforeach()
  target_link_libraries(fintan_fuzz_targets PUBLIC fintan dannan::testing PRIVATE fintan_warnings)
endif()

if(FINTAN_BUILD_FUZZING)
  include(CheckCXXSourceCompiles)
  set(CMAKE_REQUIRED_FLAGS "-fsanitize=fuzzer")
  check_cxx_source_compiles("#include <cstddef>
#include <cstdint>
extern \"C\" int LLVMFuzzerTestOneInput(const uint8_t*, size_t) { return 0; }" FINTAN_HAVE_LIBFUZZER)
  unset(CMAKE_REQUIRED_FLAGS)
  foreach(target ${FINTAN_FUZZ_TARGETS})
    add_executable(fintan_fuzz_${target} ${target}_fuzz.cpp driver.cpp)
    target_link_libraries(fintan_fuzz_${target} PRIVATE fintan dannan::testing fintan_warnings)
    if(FINTAN_HAVE_LIBFUZZER)
      target_compile_definitions(fintan_fuzz_${target} PRIVATE FINTAN_LIBFUZZER)
      target_compile_options(fintan_fuzz_${target} PRIVATE -fsanitize=fuzzer,address,undefined)
      target_link_options(fintan_fuzz_${target} PRIVATE -fsanitize=fuzzer,address,undefined)
    endif()
  endforeach()
endif()
