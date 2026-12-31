#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# fintand's own components, built over the library; the root in tools/fintand.cpp wires them.
add_library(fintan_server STATIC access.cpp api.cpp api_codec.cpp authenticator.cpp cat.cpp cluster.cpp cluster_uuid.cpp document_store.cpp highlight.cpp http_api.cpp index_mappings.cpp local_token.cpp mapping.cpp merge.cpp node_background.cpp node_owners.cpp node_shards.cpp owner_leases.cpp plain_highlighter.cpp plugin_authenticator.cpp plugin_library.cpp posix_token_file.cpp roles.cpp scatter.cpp search.cpp settings.cpp shard_codec.cpp worker.cpp)
target_include_directories(fintan_server PUBLIC ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(fintan_server PUBLIC fintan PRIVATE fintan_warnings ${CMAKE_DL_LIBS})
