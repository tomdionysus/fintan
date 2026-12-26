//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/cluster.h"

#include <cstdint>
#include <string>

namespace fintan::server {

ApiReply blocked_reply(std::string_view reason, std::string_view words) {
  namespace json = dannan::json;
  constexpr auto status = dannan::http::Status::service_unavailable;
  // Elasticsearch's own words for a block, with the design's reason in place of its block's number.
  const std::string said = "blocked by: [SERVICE_UNAVAILABLE/" + std::string(reason) + "/" + std::string(words) + "];";
  const json::object cause{{"type", "cluster_block_exception"}, {"reason", said}};
  json::object error{{"root_cause", json::array{cause}}, {"type", "cluster_block_exception"}, {"reason", said}};
  return ApiReply{.status = status, .body = json::object{{"error", std::move(error)}, {"status", static_cast<std::int64_t>(static_cast<unsigned>(status))}}};
}

}  // namespace fintan::server
