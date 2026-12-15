//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "dannan/http/server.h"
#include "dannan/json/json.h"
#include "server/access.h"

// A request to the Elasticsearch API and its answer, apart from HTTP, as the API (server/api.h) takes and gives them and
// as one node hands them to another (server/api_codec.h).

namespace fintan::server {

namespace json = dannan::json;

struct ApiRequest {
  dannan::http::Verb method = dannan::http::Verb::get;
  std::vector<std::string> segments;  // the path's, decoded; none for "/"
  std::multimap<std::string, std::string> query;
  std::string body;
  Access access;           // the caller's; nothing granted until it is set
  bool forwarded = false;  // sent here by another node: answered here, never sent on
};

struct ApiReply {
  dannan::http::Status status = dannan::http::Status::ok;
  std::optional<json::value> body;  // none for HEAD
};

}  // namespace fintan::server
