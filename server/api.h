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
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dannan/contract/time_source.h"
#include "dannan/http/server.h"
#include "dannan/json/json.h"
#include "fintan/index/indexes.h"
#include "fintan/query/search.h"
#include "fintan/schema/document.h"
#include "server/access.h"
#include "server/api_request.h"
#include "server/cat.h"
#include "server/cluster.h"
#include "server/document_store.h"
#include "server/highlight.h"
#include "server/index_mappings.h"
#include "server/owners.h"
#include "server/roles.h"
#include "server/scatter.h"

// fintand's Elasticsearch API, its index, document and search APIs (design 9, steps 9c and 10), apart from HTTP: a request is its
// method, its path's segments decoded, its query and its body, and it is answered through `respond`, once, in
// Elasticsearch's shapes, errors included. The HTTP adapter puts it on Dannan's router.
//
// Every call runs on the server's worker, one at a time, as the indexes and the document store need. Most requests
// are answered within handle(); one asking refresh=wait_for (or true) is answered by a later tick(), once every shard
// of its index has committed its writes, or when refresh_wait_ms has passed. A long _bulk is done in turns, the worker's
// other work between them, so others may see, and write among, the documents of its earlier turns.
//
// Each request carries what its caller may do (server/access.h), checked against every index it names, in its path or its
// body, before anything is said of that index: 403 whether or not it exists. A list of every index holds those the
// caller may see. Creating an index, by writing to a missing one too, needs manage; a source that adds fields to the
// mapping needs write only. The roles themselves, under _security/role, are an administrator's alone to read and change.
//
// Writes are made on the index's owner (design 9.1). On another node the request, once its caller's access is checked, is
// sent to the owner (server/owners.h) and the owner's answer given: a document's write, update or delete, a mapping's
// change, an index's creation or drop, and a _refresh. A _bulk is split by owner and its items answered in their order.
// A request sent here by another node is never sent on: if this one does not own the index either, it is answered 503.
// An owner that does not answer is a 503 too, which says that the write may have been made.
//
// An _mget reads up to bulk_items documents, in turns as a _bulk is done. Each is checked and answered by itself: one its
// caller may not read, or of a missing index, holds its error and the others stand. The answers being built are bounded
// in bytes, per caller, per index and over the node (ApiOptions); an _mget that would pass a bound is refused whole, 429
// circuit_breaking_exception, and what it held let go, as Elasticsearch's in-flight breaker refuses.
//
// _search, _count and _msearch take a list of indexes, patterns, -name after a pattern to leave one out, _all, or no
// index for every one. A pattern finds the indexes the caller may read, and no others are told of; an index named
// outright is checked by itself. Each index reads the body under its own mapping, and an index that refuses it fails the
// whole search. The answers are merged by server/merge.h. A page is bounded in bytes by a budget of its own, as an
// _mget's answers are (search_answer_bytes_*): each hit at its frame, its source as stored and its highlight as given.
// A search whose page would pass a bound is refused whole, 429 circuit_breaking_exception; an _msearch's pages are held
// until it is answered, and one that would pass a bound refuses the whole _msearch.
//
// A large index's shards are searched over the cluster's nodes (server/scatter.h), so a search may be answered after
// handle() returns. A request's indexes are all asked at once, and an _msearch's searches one after another. Shards that
// did not answer are named in "_shards", unless allow_partial_search_results=false, which makes them a 503. Of several
// indexes' errors, the first by name is given.
//
// _cluster/health and _cat tell any caller of the indexes it may see. An index is red when its store does not answer or
// what is kept of it cannot be read. Otherwise it is yellow while fewer active members host DATA than the copies kept
// (ApiOptions::copies, R): each shard is a primary and R-1 replicas, and the replicas past the hosting members are
// unassigned, as Elasticsearch counts a shard copy with no node to take it. Otherwise it is green. A health request that waits (for a
// colour, a count of nodes or of shards, or a missing index it names) is answered by a later tick(), once what it waits
// for stands, or as a 408 when its timeout has passed. _cat's tables are rendered by server/cat.h.

namespace fintan::server {

struct ApiOptions {
  std::string node_name = "fintand";
  std::string cluster_name = "fintan";
  std::string cluster_uuid;
  std::size_t shards = 1;          // an index's shards when its creation names none
  std::size_t copies = 3;          // R, the copies the store keeps of each object (storage.copies): health is yellow while fewer members host DATA
  std::size_t bulk_items = 10000;  // the most actions one _bulk takes, and documents one _mget
  std::size_t bulk_turn = 100;     // the actions of a _bulk, or documents of an _mget, done before the worker's other work; at most DocumentStore::kWriteBatch
  std::int64_t refresh_wait_ms = 30000;  // the longest a refresh waits before it is answered anyway
  // The bytes of _mget answers being built, held per caller, per index (each document's own) and over the node; an _mget
  // that would pass any is refused whole. Each must admit one answer of a source of document_bytes, the largest a write
  // brings (the root's HttpApiOptions::body_limit), and its frame (kAnswerFrame), or the API is not made.
  std::uint64_t answer_bytes_caller = std::uint64_t{128} << 20;
  std::uint64_t answer_bytes_index = std::uint64_t{256} << 20;
  std::uint64_t answer_bytes_node = std::uint64_t{512} << 20;
  // The same for search answers, _search's page and every page of an _msearch, a budget of their own: a search or an
  // _msearch that would pass any is refused whole.
  std::uint64_t search_answer_bytes_caller = std::uint64_t{128} << 20;
  std::uint64_t search_answer_bytes_index = std::uint64_t{256} << 20;
  std::uint64_t search_answer_bytes_node = std::uint64_t{512} << 20;
  std::uint64_t document_bytes = std::uint64_t{100} << 20;
};

// The bytes an _mget's answer holds for one document beside its source: its fields, and its index and id at their longest.
inline constexpr std::uint64_t kAnswerFrame = 256 + index::kMaxIndexName + schema::kMaxDocumentId;

// The version fintand answers as: the Elasticsearch API it serves.
inline constexpr std::string_view kEsVersion = "8.15.0";

class Api {
 public:
  using Respond = std::function<void(ApiReply)>;
  // A new document's id, for POST /{index}/_doc: the root's, from its randomness.
  using NewId = std::function<std::string()>;
  // Runs a job on the API's worker after what is already queued there.
  using Later = std::function<void(std::function<void()>)>;

  // `highlighters` names the engines a search may highlight with; each outlives the API, as `wall` does, which _cat's
  // times are told by, and `time`, the steady time a search's, an _msearch's or a _bulk's "took" is measured by: from
  // its start to its answer, in whole milliseconds rounded down.
  // `cluster` is this node's standing in the cluster, read at each request.
  Api(index::Indexes& indexes, DocumentStore& documents, IndexMappings& mappings, Roles& roles, Owners& owners, Scatter& scatter, const ClusterState& cluster,
      Highlighters highlighters, NewId new_id, Later later, const dannan::contract::WallClock& wall, const dannan::contract::TimeSource& time,
      ApiOptions options = {})
      : _indexes(indexes),
        _documents(documents),
        _mappings(mappings),
        _roles(roles),
        _owners(owners),
        _scatter(scatter),
        _cluster(cluster),
        _highlighters(std::move(highlighters)),
        _new_id(std::move(new_id)),
        _later(std::move(later)),
        _wall(wall),
        _time(time),
        _options(std::move(options)) {
    const auto one = _options.document_bytes + kAnswerFrame;
    for (const auto& [name, bound] : {std::pair<const char*, std::uint64_t>{"answer_bytes_caller", _options.answer_bytes_caller},
                                      {"answer_bytes_index", _options.answer_bytes_index},
                                      {"answer_bytes_node", _options.answer_bytes_node},
                                      {"search_answer_bytes_caller", _options.search_answer_bytes_caller},
                                      {"search_answer_bytes_index", _options.search_answer_bytes_index},
                                      {"search_answer_bytes_node", _options.search_answer_bytes_node}})
      if (bound < one)
        throw std::invalid_argument(std::string(name) + " is " + std::to_string(bound) + " bytes, less than one document's answer, " + std::to_string(one));
  }

  // Answers the request through `respond`, now or at a later tick.
  void handle(const ApiRequest& request, Respond respond);

  // Answers the refreshes whose writes are committed, and those past refresh_wait_ms, and the health requests met or
  // past their timeout; `now_ms` is the root's clock.
  // Called after the indexes' tick.
  void tick(std::int64_t now_ms);

  // Refreshes and health requests waiting.
  std::size_t waiting() const { return _waits.size() + _health_waits.size(); }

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

  // The indexes a search names, as written, and how names that find nothing are taken (Elasticsearch's defaults).
  struct Target {
    std::vector<std::string> names;   // none for every index
    bool ignore_unavailable = false;  // a missing index named outright is left out, not a 404
    bool allow_no_indices = true;     // a pattern that finds nothing is an empty answer, not a 404
    bool expand = true;               // patterns find open indexes, which all of fintand's are (expand_wildcards)

    // Whether it is one index, named outright: its hits' "sort" then ends with their id alone.
    bool one() const;
  };

  // What a search's URL asks beside its body.
  struct SearchOptions {
    bool typed_keys = false;
    bool total_as_int = false;
    bool partial = true;  // answered without the shards that failed, not refused
  };

  struct Question {
    std::string index;
    query::Request request;
  };

  // Every index's answer, in the questions' order.
  struct Answers {
    std::vector<query::Results> results;
    std::size_t shards = 0;
    json::array failures;  // as "_shards" gives them
  };

  // An _msearch under way.
  struct Msearch;

  // A _bulk under way: this node's part of it.
  struct Bulk;

  // An _mget under way.
  struct Mget;

  // The bytes of answers being built, by caller (its subject) and by index, and over the node.
  struct Held {
    std::map<std::string, std::uint64_t, std::less<>> callers, indexes;
    std::uint64_t node = 0;
  };

  // A budget's bounds, ApiOptions' answer_bytes_* or search_answer_bytes_*.
  struct Bounds {
    std::uint64_t caller = 0, index = 0, node = 0;
  };

  // An index as its status was read; none when its store did not answer or what is kept is not of its format: red.
  struct Seen {
    std::string name;
    std::optional<index::IndexStatus> status;
  };

  // A _cluster/health request, read.
  struct HealthAsk {
    Access access;
    Target target;
    std::string level;                       // cluster, indices or shards
    int colour = 0;                          // the colour waited for, 0 red, 1 yellow, 2 green: met by it or a better one
    std::function<bool(std::size_t)> nodes;  // whether this many nodes will do; empty for any
    std::size_t shards = 0;                  // active, at least
    std::int64_t timeout_ms = 30000;
  };

  struct HealthWait {
    HealthAsk ask;
    Respond respond;
    std::optional<std::int64_t> deadline;  // set at the first tick that sees it
    std::int64_t next = 0;                 // not looked at again before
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
  void refresh(const ApiRequest& request, const std::vector<std::string>& names, const Respond& respond);
  void bulk(const ApiRequest& request, const std::string& default_index, const Respond& respond);
  // Does one turn of its actions, writes them, and leaves the rest for later, or finishes.
  void go_on(const std::shared_ptr<Bulk>& run);
  void mget(const ApiRequest& request, const std::string& default_index, const Respond& respond);
  // Reads one turn of its documents, and leaves the rest for later, or answers.
  void go_on(const std::shared_ptr<Mget>& run);
  // Holds `bytes` more of a request's answer, `own`, on `index`, in the budget `all` under `bounds`; false, holding nothing
  // more, when that would pass a bound.
  static bool hold(Held& all, Held& own, const Bounds& bounds, const std::string& caller, const std::string& index, std::uint64_t bytes);
  // Lets go of all a request holds, `own`, in `all`.
  static void let_go(Held& all, Held& own);
  // The other node this request's part on `index` is for, as this node's view of the owners has it; none when it is done
  // here.
  std::optional<std::string> owner_of(const ApiRequest& request, const std::string& index);
  // The other node a write to `index` goes to. Where this node's view names no owner, this node takes the index; refused,
  // the write goes to the holder the store named. None when this node owns the index or has taken it, when the request
  // was forwarded (it goes no further), and when no owner could be named: the write here then answers why.
  std::optional<std::string> writer_of(const ApiRequest& request, const std::string& index);
  // Sends a write to the index's owner, as writer_of names it, to be answered from there; false when it is done here.
  bool forward(const ApiRequest& request, const std::string& index, const Respond& respond);
  // Sends the request to `node`, to be answered from there; false when there is none.
  bool forward_to(const std::optional<std::string>& node, const ApiRequest& request, const Respond& respond);
  // _search, _count or _msearch, `kind`, on the indexes the path names.
  void search_request(const ApiRequest& request, std::string_view names, std::string_view kind, const Respond& respond);
  // The target's indexes, by name. Throws for one the caller may not read, and for what finds nothing unless the target allows it.
  std::vector<std::string> resolve(const Access& access, const Target& target);
  // The target's patterns expanded over the standing indexes `visible` lets through, and each name written outright that
  // `outright` answers true for, in order.
  std::vector<std::string> expanded(const Target& target, const std::function<bool(const std::string&)>& visible,
                                    const std::function<bool(const std::string&)>& outright);
  // The target's indexes that the caller may see, with the status of each, and those named outright that are missing.
  // Throws for one named outright that the caller may not see.
  std::vector<Seen> look(const Access& access, const Target& target, std::vector<std::string>& missing);
  void health_request(const ApiRequest& request, const Respond& respond);
  // The answer; none while what is asked does not stand, unless this is its `last` look.
  std::optional<ApiReply> health(const HealthAsk& ask, bool last);
  bool cat_request(const ApiRequest& request, const Respond& respond);
  std::vector<std::vector<CatCell>> cat_rows(const ApiRequest& request, std::string_view kind, std::string_view names);
  // One search or count over the target's indexes, answered through `respond`, errors found while searching included.
  // Throws, as handle() catches and before anything is asked, for what the names, the access or the body refuse. Its page
  // is held in the search budget until it is answered, or, within an _msearch `in`, until the _msearch is.
  void search(const Access& access, const Target& target, const json::value& body, const SearchOptions& options, const Respond& respond,
              const std::shared_ptr<Msearch>& in = {});
  void count(const Access& access, const Target& target, const json::value& body, const Respond& respond);
  // Searches every index at once, then answers with what `reply` makes of it, or throws.
  void ask(std::vector<Question> questions, std::function<ApiReply(Answers)> reply, const Respond& respond);
  void msearch(const ApiRequest& request, const Target& default_target, const Respond& respond);
  // Goes on with its searches until one is not answered at once, or all are.
  void go_on(const std::shared_ptr<Msearch>& run);

  // Claims and clears the name, creates the index and keeps its mapping. Throws Refusal-shaped errors (api.cpp).
  void create_index(const std::string& name, const Mapping& mapping, std::size_t shards);
  void drop_index(const std::string& name);
  json::object mapping_json(const std::string& name);
  // Makes the index ready for a source: created if missing, its mapping grown by the fields the source adds. `known` is
  // the mapping as last read, read here when it is none.
  void admit(const Access& access, const std::string& index, const json::value& source, std::optional<Mapping>& known);
  // What an update comes to: the write to make, or its answer when there is none to make.
  struct Updated {
    json::value source;
    Expect expect;
    std::optional<Outcome> answer;
  };
  Updated updated(const std::string& index, const std::string& id, const json::value& body, const Expect& expect);
  Outcome update(const Access& access, const std::string& index, const std::string& id, const json::value& body, const Expect& expect);
  // The write as answered, noted for _refresh.
  Outcome wrote(const std::string& index, const std::string& id, const Written& written);
  // Answers now, or once the writes are committed when the refresh asks.
  void finish(ApiReply reply, Refresh refresh, Writes writes, const Respond& respond);
  bool landed(const Writes& writes);
  // The whole milliseconds since `start`, rounded down: a "took".
  std::int64_t took(dannan::contract::TimePoint start) const;

  index::Indexes& _indexes;
  DocumentStore& _documents;
  IndexMappings& _mappings;
  Roles& _roles;
  Owners& _owners;
  Scatter& _scatter;
  const ClusterState& _cluster;
  Highlighters _highlighters;
  NewId _new_id;
  Later _later;
  const dannan::contract::WallClock& _wall;
  const dannan::contract::TimeSource& _time;
  ApiOptions _options;
  std::vector<Wait> _waits;
  std::vector<HealthWait> _health_waits;
  std::map<std::string, std::uint64_t, std::less<>> _last;  // each index's greatest _seq_no written here
  Held _held;                                               // _mget answers being built
  Held _searches_held;                                      // search pages being built, and _msearch pages until their _msearch is answered
};

}  // namespace fintan::server
