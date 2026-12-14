#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# A host of the installed package, as Anghammarad is: it must find fintan at the exact version, and through it Dagda
# and Dannan, and link fintan::fintan alone.
cmake_minimum_required(VERSION 3.24)
project(fintan_package_consumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(fintan ${FINTAN_EXPECTED_VERSION} CONFIG REQUIRED)
add_executable(consumer consumer.cpp)
target_link_libraries(consumer PRIVATE fintan::fintan)
