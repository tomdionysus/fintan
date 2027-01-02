#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# The Lugh authenticator plugin (design 9.3), loaded by fintand at run time. The one place Lugh is linked.
find_package(lugh 0.8.0 CONFIG REQUIRED)

# Everything but the entry, for the plugin and its tests.
add_library(fintan_auth_lugh_parts STATIC basic_check.cpp key_file.cpp ldap.cpp ldaps_directory.cpp settings.cpp token_check.cpp
            token_groups.cpp)
set_target_properties(fintan_auth_lugh_parts PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(fintan_auth_lugh_parts PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(fintan_auth_lugh_parts PUBLIC lugh::client dannan::dannan PRIVATE fintan_warnings)

add_library(fintan_auth_lugh MODULE plugin.cpp)
# No hidden visibility: exports.map says what is exported, and it could not export what the compiler had hidden.
set_target_properties(fintan_auth_lugh PROPERTIES PREFIX "" OUTPUT_NAME fintand_auth_lugh
                                                 LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/exports.map)
target_include_directories(fintan_auth_lugh PRIVATE ${PROJECT_SOURCE_DIR}/server/include)
target_link_libraries(fintan_auth_lugh PRIVATE fintan_auth_lugh_parts fintan_warnings)
target_link_options(fintan_auth_lugh PRIVATE -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map)
# Every symbol resolved at link time, except under a sanitizer: clang links a sanitizer's runtime into the program
# alone, so a sanitized module leaves the runtime's symbols (__tsan_init, __asan_init) for fintand to provide.
if(DANNAN_SANITIZE STREQUAL "")
  target_link_options(fintan_auth_lugh PRIVATE -Wl,--no-undefined)
endif()
install(TARGETS fintan_auth_lugh LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/fintand)
