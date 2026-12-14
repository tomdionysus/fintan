#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# fintand, the server and its composition root: a host of the library like any other.
add_executable(fintand fintand.cpp)
target_link_libraries(fintand PRIVATE fintan fintan_warnings)

install(TARGETS fintand RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
