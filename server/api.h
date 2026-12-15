//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "dannan/http/server.h"
#include "dannan/json/json.h"
#include "fintan/index/indexes.h"
#include "server/access.h"
#include "server/document_store.h"
#include "server/highlight.h"
#include "server/index_mappings.h"
#include "server/roles.h"

// fintand's Elasticsearch API, its index, document and search APIs (design 9, steps 9c and 10), apart from HTTP: a request is its
// method, its path's segments decoded, its query and its body, and it is answered through `respond`, once, in
// Elasticsearch's shapes, errors included. The HTTP adapter puts it on Dannan's router.
//
// Every call runs on the server's worker, one at a time, as the indexes and the document store need. Most requests
// are answered within handle(); one asking refresh=wait_for (or true) is answered by a later tick(), once every shard
// of its index has committed its writes, or when refresh_wait_ms has passed.
//
// Each request carries what its caller may do (server/access.h), checked against every index it names, in its path or its
// body, before anything is said of that index: 403 whether or not it exists. A list of every index holds those the
// caller may see. Creating an index, by writing to a missing one too, needs manage; a source that adds fields to the
// mapping needs write only. The roles themselves, under _security/role, are an administrator's alone to read and change.
//
// Writes are made on the index's owner: on another node they are answered 503 until forwarding comes (design 9.1).

namespace fintan::server {

namespace json = dannan::json;

struct ApiOptions {
  std::string node_name = "fintand";
  std::string cluster_name = "fintan";
  std::string cluster_uuid;
  std::size_t shards = 1;                // an index's shards when its creation names none
  std::size_t bulk_items = 10000;        // the most actions one _bulk takes
  std::int64_t refresh_wait_ms = 30000;  // the longest a refresh waits before it is answered anyway
};

// The version fintand answers as: the Elasticsearch API it serves.
inline constexpr std::string_view kEsVersion = "8.15.0";

struct ApiRequest {
  dannan::http::Verb method = dannan::http::Verb::get;
  std::vector<std::string> segments;  // the path's, decoded; none for "/"
  std::multimap<std::string, std::string> query;
  std::string body;
  Access access;  // the caller's; nothing granted until it is set
};

struct ApiReply {
  dannan::http::Status status = dannan::http::Status::ok;
  std::optional<json::value> body;  // none for HEAD
};

class Api {
 public:
  using Respond = std::function<void(ApiReply)>;
  // A new document's id, for POST /{index}/_doc: the root's, from its randomness.
  using NewId = std::function<std::string()>;

  // `highlighters` names the engines a search may highlight with; each outlives the API.
  Api(index::Indexes& indexes, DocumentStore& documents, IndexMappings& mappings, Roles& roles, Highlighters highlighters, NewId new_id,
      ApiOptions options = {})
      : _indexes(indexes),
        _documents(documents),
        _mappings(mappings),
        _roles(roles),
        _highlighters(std::move(highlighters)),
        _new_id(std::move(new_id)),
        _options(std::move(options)) {}

  // Answers the request through `respond`, now or at a later tick.
  void handle(const ApiRequest& request, Respond respond);

  // Answers the refreshes whose writes are committed, and those past refresh_wait_ms; `now_ms` is the root's clock.
  // Called after the indexes' tick.
  void tick(std::int64_t now_ms);

  // Refreshes waiting.
  std::size_t waiting() const { return _waits.size(); }

 private:
  // Each index written and the greatest _seq_no written to it.
  using Writes = std::vector<std::pair<std::string, std::uint64_t>>;

  // A request's refresh: none, wait_for, or true (answered as wait_for, saying it forced one).
  enum class Refresh { none, wait, forced };

  struct Wait {
    Writes writes;
    ApiReply reply;
    Respond respond;
    std::optional<std::int64_t> deadline;  // set at the first tick that sees it
  };

  // One document's write or update as answered: its status and body, and its _seq_no when it wrote one.
  struct Outcome {
    dannan::http::Status status = dannan::http::Status::ok;
    json::object body;
    std::optional<std::uint64_t> seq;
  };

  void route(const ApiRequest& request, const Respond& respond);
  bool security_request(const ApiRequest& request, const Respond& respond);
  bool index_request(const ApiRequest& request, const Respond& respond);
  bool document_request(const ApiRequest& request, const Respond& respond);
  void index_document(const ApiRequest& request, const Respond& respond, const std::string& id, bool create);
  void get_document(const ApiRequest& request, const Respond& respond, const std::string& id, bool source_only);
  void delete_document(const ApiRequest& request, const Respond& respond, const std::string& id);
  void update_document(const ApiRequest& request, const Respond& respond, const std::string& id);
  void put_mapping(const ApiRequest& request, const Respond& respond);
  void refresh(const std::vector<std::string>& names, const Respond& respond);
  ApiReply bulk(const ApiRequest& request, const std::string& default_index, Writes& writes);
  // One index's search or count, the body read under its mapping. Throws as handle() catches.
  json::object search_index(const Access& access, const std::string& index, const json::value& body, bool typed_keys, bool total_as_int);
  json::object count_index(const Access& access, const std::string& index, const json::value& body);
  void msearch(const ApiRequest& request, const std::string& default_index, const Respond& respond);

  // Claims and clears the name, creates the index and keeps its mapping. Throws Refusal-shaped errors (api.cpp).
  void create_index(const std::string& name, const Mapping& mapping, std::size_t shards);
  void drop_index(const std::string& name);
  json::object mapping_json(const std::string& name);
  // Writes a source: the index created if missing, its mapping grown by the fields the source adds, then the document.
  Written write(const Access& access, const std::string& index, const std::string& id, const json::value& source, std::string_view text, const Expect& expect);
  Outcome update(const Access& access, const std::string& index, const std::string& id, const json::value& body, const Expect& expect);
  // The write as answered, noted for _refresh.
  Outcome wrote(const std::string& index, const std::string& id, const Written& written);
  // Answers now, or once the writes are committed when the refresh asks.
  void finish(ApiReply reply, Refresh refresh, Writes writes, const Respond& respond);
  bool landed(const Writes& writes);

  index::Indexes& _indexes;
  DocumentStore& _documents;
  IndexMappings& _mappings;
  Roles& _roles;
  Highlighters _highlighters;
  NewId _new_id;
  ApiOptions _options;
  std::vector<Wait> _waits;
  std::map<std::string, std::uint64_t, std::less<>> _last;  // each index's greatest _seq_no written here
};

}  // namespace fintan::server
