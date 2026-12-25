#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

cmake_minimum_required(VERSION 3.24)

# The tag, this number and --version are the same.
project(fintan VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Executables at the top of the build tree: ./build/fintan_tests.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(FINTAN_BUILD_TESTING "Build fintan_tests (GoogleTest)" OFF)
option(FINTAN_BUILD_SERVER "Build fintand, the server" ON)
option(FINTAN_BUILD_AUTH_LUGH "Build the Lugh authenticator plugin (needs lugh-dev)" OFF)
option(FINTAN_BUILD_FUZZING "Build each fuzz target as its own binary" OFF)
option(FINTAN_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

# The stack Fintan was built and tested on: Dannan by minor, at least this patch; Dagda's package takes its exact version
# only, so each Dagda patch moves its pin. The two are moved together, with DANNAN_TAG and DAGDA_TAG in tools/ci.sh.
# Build-ahead (this branch, merged only after the upstream tags): Dannan develop 5ad4c7ea, 0.16.0 untagged, and Dagda
# c32134309 on it, whose version string still says 0.8.6.
set(FINTAN_DANNAN_MINIMUM 0.16.0)
set(FINTAN_DAGDA_MINIMUM 0.8.6)
find_package(dannan ${FINTAN_DANNAN_MINIMUM} CONFIG REQUIRED)
find_package(dagda ${FINTAN_DAGDA_MINIMUM} CONFIG REQUIRED)
find_package(Threads REQUIRED)

# Dannan's one sanitizer switch, honoured by name for Fintan's own targets: `address` (ASan with UBSan) or `thread`
# (TSan). An installed Dannan or Dagda never carries the flags, so tools/ci.sh builds both with the same one.
set(DANNAN_SANITIZE "" CACHE STRING "Sanitizer for Fintan's targets: empty, address or thread")
if(DANNAN_SANITIZE STREQUAL "address")
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
elseif(DANNAN_SANITIZE STREQUAL "thread")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
elseif(NOT DANNAN_SANITIZE STREQUAL "")
  message(FATAL_ERROR "DANNAN_SANITIZE is address, thread or empty, not '${DANNAN_SANITIZE}'")
endif()
include(GNUInstallDirs)

# Not installed or exported: only Fintan's own targets carry the warnings.
add_library(fintan_warnings INTERFACE)
target_compile_options(fintan_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  # The lock annotations are checked, not decorative.
  target_compile_options(fintan_warnings INTERFACE $<$<COMPILE_LANGUAGE:CXX>:-Wthread-safety>)
endif()
if(FINTAN_WARNINGS_AS_ERRORS)
  target_compile_options(fintan_warnings INTERFACE -Werror)
endif()

configure_file(fintan/include/fintan/version.h.in ${PROJECT_BINARY_DIR}/generated/fintan/version.h @ONLY)

add_subdirectory(fintan)
if(FINTAN_BUILD_SERVER OR FINTAN_BUILD_TESTING)
  add_subdirectory(server)
endif()
if(FINTAN_BUILD_SERVER)
  add_subdirectory(tools)
  # The authenticator plugin's C header, which plugins are built against.
  install(DIRECTORY server/include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
endif()
if(FINTAN_BUILD_AUTH_LUGH)
  add_subdirectory(plugins/auth_lugh)
endif()

if(FINTAN_BUILD_TESTING)
  find_package(GTest 1.14 CONFIG REQUIRED)
endif()
if(FINTAN_BUILD_TESTING OR FINTAN_BUILD_FUZZING)
  add_subdirectory(fintan/fuzz)
endif()
if(FINTAN_BUILD_TESTING)
  add_subdirectory(fintan/test)
endif()
