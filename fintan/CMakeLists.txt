#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# The library: a hosted system on Dannan and Dagda, linked by fintand and by any other host. It links those two
# only; nothing of the server's, and no authenticator, is ever included from here (fintan/test/dependency_check_test.cpp).
# The Unicode tables, generated at build time from the UCD files kept in unicode/data/ by tools/ucd_gen.cpp, a build
# tool run on the build machine and never installed.
add_executable(fintan_ucd_gen ${PROJECT_SOURCE_DIR}/tools/ucd_gen.cpp)
target_link_libraries(fintan_ucd_gen PRIVATE fintan_warnings)
set(FINTAN_UCD_DATA ${CMAKE_CURRENT_SOURCE_DIR}/unicode/data)
set(FINTAN_UCD_TABLES ${PROJECT_BINARY_DIR}/generated/fintan/unicode/ucd_tables.inc)
add_custom_command(
  OUTPUT ${FINTAN_UCD_TABLES}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${PROJECT_BINARY_DIR}/generated/fintan/unicode
  COMMAND fintan_ucd_gen ${FINTAN_UCD_DATA} ${FINTAN_UCD_TABLES}
  DEPENDS fintan_ucd_gen ${FINTAN_UCD_DATA}/UnicodeData.txt ${FINTAN_UCD_DATA}/DerivedNormalizationProps.txt
          ${FINTAN_UCD_DATA}/WordBreakProperty.txt ${FINTAN_UCD_DATA}/emoji-data.txt
  COMMENT "Generating the Unicode tables from the UCD"
  VERBATIM)

add_library(fintan SHARED
  analysis/analyser.cpp
  analysis/porter2.cpp
  index/indexes.cpp
  index/manifest.cpp
  index/record.cpp
  index/shard.cpp
  query/search.cpp
  query/term_match.cpp
  query/trigram.cpp
  reference/reference_index.cpp
  schema/codec.cpp
  schema/document.cpp
  schema/schema.cpp
  segment/encoding.cpp
  segment/segment.cpp
  segment/searcher.cpp
  segment/writer.cpp
  store/dagda_store.cpp
  unicode/normalize.cpp
  unicode/ucd.cpp
  unicode/utf8.cpp
  unicode/word_break.cpp
  version.cpp
  ${FINTAN_UCD_TABLES}
)
add_library(fintan::fintan ALIAS fintan)
target_include_directories(fintan
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>
    $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/generated>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(fintan
  PUBLIC dagda::dagda dannan::dannan Threads::Threads
  PRIVATE fintan_warnings
)
# Scores are compared exactly, by cursors and by the differential gates, so every machine must round alike: no fused
# multiply-add where one compiler or target contracts and another does not (clang on aarch64 and GCC contract by
# default; x86-64 without FMA cannot).
target_compile_options(fintan PRIVATE -ffp-contract=off)
# The SONAME is the whole version, as Dannan's and Dagda's: no release promises another's ABI yet, so a host built
# against one refuses to load another.
set_target_properties(fintan PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION} EXPORT_NAME fintan)

# Installed for the hosts (Anghammarad first): find_package(fintan 0.1.0 CONFIG), the exact version, then link
# fintan::fintan, which brings Dagda and Dannan with it. Headers keep their tree, so "fintan/x.h" includes the same
# installed as in the tree; the tests are not installed.
include(CMakePackageConfigHelpers)
install(TARGETS fintan EXPORT fintanTargets LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/fintan FILES_MATCHING PATTERN "*.h" PATTERN "include" EXCLUDE
        PATTERN "test" EXCLUDE PATTERN "fuzz" EXCLUDE)
install(FILES ${PROJECT_BINARY_DIR}/generated/fintan/version.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/fintan)
install(EXPORT fintanTargets NAMESPACE fintan:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fintan)
configure_package_config_file(${PROJECT_SOURCE_DIR}/cmake/fintanConfig.cmake.in ${PROJECT_BINARY_DIR}/fintanConfig.cmake
                              INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fintan)
# As the SONAME: only the exact version is compatible until a release promises an ABI.
write_basic_package_version_file(${PROJECT_BINARY_DIR}/fintanConfigVersion.cmake COMPATIBILITY ExactVersion)
install(FILES ${PROJECT_BINARY_DIR}/fintanConfig.cmake ${PROJECT_BINARY_DIR}/fintanConfigVersion.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fintan)
