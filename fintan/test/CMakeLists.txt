#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# One binary, run directly: ./build/fintan_tests. Dannan's and Dagda's fixtures are installed with them,
# header-only (dagda::test_fixtures); Fintan's own live in fixtures/ here.
add_executable(fintan_tests
  analysis_analyser_test.cpp
  analysis_porter2_test.cpp
  format3_refusal_test.cpp
  index_indexes_test.cpp
  index_manifest_test.cpp
  index_merge_test.cpp
  index_record_test.cpp
  index_shard_dagda_test.cpp
  index_shard_test.cpp
  measure_dagda_test.cpp
  query_search_test.cpp
  query_term_match_test.cpp
  query_trigram_test.cpp
  reference_reference_index_aggregation_test.cpp
  reference_reference_index_sort_test.cpp
  reference_reference_index_test.cpp
  schema_codec_test.cpp
  schema_document_test.cpp
  schema_schema_test.cpp
  segment_encoding_test.cpp
  segment_merge_test.cpp
  segment_searcher_test.cpp
  segment_fields_test.cpp
  segment_wildcard_test.cpp
  segment_columns_test.cpp
  segment_segment_test.cpp
  segment_terms_test.cpp
  server_access_test.cpp
  server_api_codec_test.cpp
  server_api_test.cpp
  server_forwarding_test.cpp
  server_authenticator_test.cpp
  server_cat_test.cpp
  server_cluster_restart_test.cpp
  server_cluster_uuid_test.cpp
  server_document_store_test.cpp
  server_health_test.cpp
  server_http_api_test.cpp
  server_index_mappings_test.cpp
  server_local_token_test.cpp
  server_mapping_test.cpp
  server_merge_test.cpp
  server_node_background_test.cpp
  server_node_owners_dagda_test.cpp
  server_node_shards_dagda_test.cpp
  server_owner_leases_test.cpp
  server_plugin_authenticator_test.cpp
  server_roles_test.cpp
  server_scatter_test.cpp
  server_scattered_api_test.cpp
  server_search_test.cpp
  server_settings_test.cpp
  server_several_indexes_test.cpp
  server_shard_codec_test.cpp
  server_worker_test.cpp
  store_at_once_test.cpp
  store_dagda_test.cpp
  store_fake_test.cpp
  dependency_check_test.cpp
  fuzz_smoke_test.cpp
  ioc_check_test.cpp
  source_tree.cpp
  unicode_normalize_test.cpp
  unicode_ucd_test.cpp
  unicode_utf8_test.cpp
  unicode_word_break_test.cpp
  version_test.cpp
)
target_include_directories(fintan_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# The fuzz targets' registrations, run by the smoke test.
target_link_libraries(fintan_tests PRIVATE fintan fintan_server fintan_fuzz_targets dagda::test_fixtures OpenSSL::SSL OpenSSL::Crypto GTest::gtest_main fintan_warnings)
# The IoC and dependency checks read the sources they check; the version test compares with the project and its pins.
target_compile_definitions(fintan_tests PRIVATE FINTAN_SOURCE_DIR="${PROJECT_SOURCE_DIR}" FINTAN_PROJECT_VERSION="${PROJECT_VERSION}"
                                                FINTAN_DANNAN_MINIMUM="${FINTAN_DANNAN_MINIMUM}" FINTAN_DAGDA_MINIMUM="${FINTAN_DAGDA_MINIMUM}")
# The authenticator plugin the tests load through the real loader, in C to prove the ABI's header is C, and a shared
# library that is not a plugin.
enable_language(C)
add_library(fintan_test_authenticator_plugin MODULE plugin/test_authenticator_plugin.c)
target_include_directories(fintan_test_authenticator_plugin PRIVATE ${PROJECT_SOURCE_DIR}/server/include)
add_library(fintan_test_not_a_plugin MODULE plugin/not_a_plugin.c)
foreach(plugin fintan_test_authenticator_plugin fintan_test_not_a_plugin)
  set_target_properties(${plugin} PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_link_libraries(${plugin} PRIVATE fintan_warnings)
endforeach()
add_dependencies(fintan_tests fintan_test_authenticator_plugin fintan_test_not_a_plugin)
target_compile_definitions(fintan_tests PRIVATE FINTAN_TEST_PLUGIN="$<TARGET_FILE:fintan_test_authenticator_plugin>"
                                                FINTAN_TEST_NOT_A_PLUGIN="$<TARGET_FILE:fintan_test_not_a_plugin>")
# The Lugh plugin's, when it is built: its parts linked, and the library loaded as fintand loads it.
if(FINTAN_BUILD_AUTH_LUGH)
  target_sources(fintan_tests PRIVATE auth_lugh_test.cpp)
  target_link_libraries(fintan_tests PRIVATE fintan_auth_lugh_parts)
  add_dependencies(fintan_tests fintan_auth_lugh)
  target_compile_definitions(fintan_tests PRIVATE FINTAN_LUGH_PLUGIN="$<TARGET_FILE:fintan_auth_lugh>")
endif()
# Tests write only inside the build tree.
target_compile_definitions(fintan_tests PRIVATE DANNAN_TEST_TEMP_ROOT="${PROJECT_BINARY_DIR}/test-tmp")
