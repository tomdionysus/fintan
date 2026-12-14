#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# fintand, the server and its composition root: a host of the library like any other.
add_executable(fintand fintand.cpp)
target_link_libraries(fintand PRIVATE fintan_server fintan_warnings)

install(TARGETS fintand RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# fintan_measure: index and query rates over the in-memory store, measured, not asserted (design 7). Not installed.
if(FINTAN_BUILD_TESTING)
  add_executable(fintan_measure fintan_measure.cpp)
  target_include_directories(fintan_measure PRIVATE ${PROJECT_SOURCE_DIR})
  target_link_libraries(fintan_measure PRIVATE fintan fintan_warnings)
endif()
