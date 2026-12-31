//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/api.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "fintan/schema/schema.h"
#include "fintan/segment/encoding.h"
#include "fintan/version.h"
#include "server/merge.h"
#include "server/search.h"

namespace fintan::server {

namespace {

using dannan::http::Status;
using dannan::http::Verb;

// A refusal Elasticsearch names, with its status.
class Refusal : public std::runtime_error {
 public:
  Refusal(Status status, std::string type, const std::string& reason) : std::runtime_error(reason), _status(status), _type(std::move(type)) {}
  Status status() const { return _status; }
  const std::string& type() const { return _type; }

 private:
  Status _status;
  std::string _type;
};

struct Failure {
  Status status;
  std::string type;
  std::string reason;
};

// Within a catch: the exception in Elasticsearch's terms.
Failure classify() {
  try {
    throw;
  } catch (const Refusal& e) {
    return {e.status(), e.type(), e.what()};
  } catch (const EsError& e) {
    return {Status::bad_request, e.type(), e.what()};
  } catch (const VersionConflict& e) {
    return {Status::conflict, "version_conflict_engine_exception", e.what()};
  } catch (const NotOwner& e) {
    return {Status::service_unavailable, "unavailable_shards_exception", e.what()};
  } catch (const store::Unavailable& e) {
    return {Status::service_unavailable, "unavailable_shards_exception", e.what()};
  } catch (const std::invalid_argument& e) {
    return {Status::bad_request, "illegal_argument_exception", e.what()};
  } catch (const std::exception& e) {
    return {Status::internal_server_error, "exception", e.what()};
  }
}

// An owner that did not answer. What it was asked may have been done.
Failure silent(const std::string& why) {
  return {Status::service_unavailable, "unavailable_shards_exception", "the index's owner did not answer, and the write may have been made: " + why};
}

json::value num(std::uint64_t value) { return static_cast<std::int64_t>(value); }
json::value code(Status status) { return static_cast<std::int64_t>(static_cast<unsigned>(status)); }

ApiReply answer(Status status, json::value body) { return ApiReply{.status = status, .body = std::move(body)}; }

ApiReply failure_reply(const Failure& failure) {
  const json::object cause{{"type", failure.type}, {"reason", failure.reason}};
  json::object error{{"root_cause", json::array{cause}}, {"type", failure.type}, {"reason", failure.reason}};
  return answer(failure.status, json::object{{"error", std::move(error)}, {"status", code(failure.status)}});
}

Refusal index_missing(std::string_view name) { return Refusal(Status::not_found, "index_not_found_exception", "no such index [" + std::string(name) + "]"); }

Refusal forbidden(const Access& access, std::string_view needed, std::string_view index) {
  return Refusal(Status::forbidden, "security_exception",
                 "[" + std::string(needed) + "] on index [" + std::string(index) + "] is not granted to [" + access.subject() + "]");
}

void require(const Access& access, Privilege privilege, std::string_view index) {
  if (!access.may(privilege, index)) throw forbidden(access, privilege_name(privilege), index);
}

// To see an index's mapping and settings, or that it exists.
void require_sight(const Access& access, std::string_view index) {
  if (!access.may_see(index)) throw forbidden(access, "read, write or manage", index);
}

bool may_refresh(const Access& access, std::string_view index) { return access.may(Privilege::write, index) || access.may(Privilege::manage, index); }

std::string text_of(const json::value& value) {
  const auto bytes = json::to_bytes(value);
  return std::string(bytes.begin(), bytes.end());
}

json::value parse_body(std::string_view text) {
  std::string why;
  auto parsed = json::parse(text, &why);
  if (!parsed) throw Refusal(Status::bad_request, "x_content_parse_exception", "the body is not JSON: " + why);
  return std::move(*parsed);
}

const json::object& object_of(const json::value& value, std::string_view what) {
  if (!value.is_object()) throw Refusal(Status::bad_request, "x_content_parse_exception", std::string(what) + ": an object");
  return value.as_object();
}

std::optional<std::uint64_t> digits(std::string_view text) {
  std::uint64_t value = 0;
  if (text.empty()) return std::nullopt;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc() || end != text.data() + text.size()) return std::nullopt;
  return value;
}

std::string path_of(const ApiRequest& request) {
  std::string path;
  for (const auto& segment : request.segments) path += "/" + segment;
  return path.empty() ? "/" : path;
}

std::optional<std::string> param(const ApiRequest& request, const std::string& name) {
  std::optional<std::string> out;
  for (auto [at, end] = request.query.equal_range(name); at != end; ++at) out = at->second;
  return out;
}

// A waiting health request reads every index it asks of, so it is looked at no more often than this.
constexpr std::int64_t kHealthEveryMs = 500;

// The query parameters every endpoint takes.
constexpr std::string_view kAnyRequest[] = {"pretty", "human", "error_trace"};

// Refuses a query parameter the endpoint does not take, as Elasticsearch does.
void allow(const ApiRequest& request, const std::vector<std::string_view>& names) {
  for (const auto& [name, value] : request.query) {
    if (std::find(std::begin(kAnyRequest), std::end(kAnyRequest), name) != std::end(kAnyRequest)) continue;
    if (std::find(names.begin(), names.end(), name) != names.end()) continue;
    if (name == "version" || name == "version_type")
      throw Refusal(Status::bad_request, "action_request_validation_exception",
                    "Validation Failed: 1: internal versioning can not be used for optimistic concurrency control. Please use `if_seq_no` and "
                    "`if_primary_term` instead;");
    throw std::invalid_argument("request [" + path_of(request) + "] contains unrecognized parameter: [" + name + "]");
  }
}

std::uint64_t condition(std::string_view text, std::string_view name) {
  const auto value = digits(text);
  if (!value) throw std::invalid_argument("Failed to parse value [" + std::string(text) + "] of [" + std::string(name) + "]");
  return *value;
}

void check_expect(const Expect& expect) {
  if (expect.if_seq_no.has_value() != expect.if_primary_term.has_value())
    throw Refusal(Status::bad_request, "action_request_validation_exception", "Validation Failed: 1: if_seq_no and if_primary_term are given together;");
}

Expect expect_of(const ApiRequest& request) {
  Expect expect;
  if (const auto seq = param(request, "if_seq_no")) expect.if_seq_no = condition(*seq, "if_seq_no");
  if (const auto term = param(request, "if_primary_term")) expect.if_primary_term = condition(*term, "if_primary_term");
  check_expect(expect);
  return expect;
}

std::string_view result_name(Result result) {
  switch (result) {
    case Result::created:
      return "created";
    case Result::updated:
      return "updated";
    case Result::deleted:
      return "deleted";
    case Result::not_found:
      return "not_found";
  }
  return "updated";
}

Status status_of(Result result) {
  if (result == Result::created) return Status::created;
  if (result == Result::not_found) return Status::not_found;
  return Status::ok;
}

json::object shards_json(std::uint64_t total) { return json::object{{"total", num(total)}, {"successful", num(total)}, {"failed", 0}}; }

json::object write_json(std::string_view index, std::string_view id, const Written& written) {
  json::object out{{"_index", index}, {"_id", id}, {"_version", num(written.version)}, {"result", result_name(written.result)}, {"_shards", shards_json(1)}};
  if (written.result != Result::not_found) {
    out["_seq_no"] = num(written.seq_no);
    out["_primary_term"] = num(written.primary_term);
  }
  return out;
}

bool flag_of(const json::value& value, std::string_view name) {
  if (value.is_bool()) return value.as_bool();
  if (value.is_string() && (value.as_string() == "true" || value.as_string() == "false")) return value.as_string() == "true";
  throw Refusal(Status::bad_request, "x_content_parse_exception", "[UpdateRequest] [" + std::string(name) + "]: true or false");
}

// A partial document merged into a source: objects merged by key, any other value replaced.
void merge_into(json::object& into, const json::object& from) {
  for (const auto& [key, value] : from) {
    auto* standing = into.if_contains(key);
    if (standing != nullptr && standing->is_object() && value.is_object())
      merge_into(standing->as_object(), value.as_object());
    else
      into[key] = value;
  }
}

std::uint64_t count_of(const json::value& value, std::string_view name, std::uint64_t least, std::uint64_t most) {
  std::optional<std::uint64_t> count;
  if (value.is_uint64()) count = value.as_uint64();
  if (value.is_int64() && value.as_int64() >= 0) count = static_cast<std::uint64_t>(value.as_int64());
  if (value.is_string()) count = digits(value.as_string());
  if (!count || *count < least || *count > most)
    throw std::invalid_argument("Failed to parse value [" + text_of(value) + "] for setting [index." + std::string(name) + "]: " + std::to_string(least) +
                                " to " + std::to_string(most));
  return *count;
}

// An index's settings, flat or nested under "index": the shards; the replicas, which the store keeps, read and passed.
void read_settings(const json::object& from, const std::string& prefix, std::size_t& shards) {
  for (const auto& [key, value] : from) {
    auto name = prefix + std::string(key);
    if (name.starts_with("index.")) name = name.substr(6);
    if (name == "index" && value.is_object()) {
      read_settings(value.as_object(), "index.", shards);
    } else if (name == "number_of_shards") {
      shards = static_cast<std::size_t>(count_of(value, name, 1, 1024));
    } else if (name == "number_of_replicas") {
      count_of(value, name, 0, 1024);
    } else {
      throw std::invalid_argument("unknown setting [index." + name + "]: fintand takes index.number_of_shards and index.number_of_replicas");
    }
  }
}

void check_name(const std::string& name) {
  try {
    index::check_index_name(name);
  } catch (const std::invalid_argument& e) {
    throw Refusal(Status::bad_request, "invalid_index_name_exception", "Invalid index name [" + name + "], " + e.what());
  }
}

void add_write(std::vector<std::pair<std::string, std::uint64_t>>& writes, const std::string& index, std::uint64_t seq) {
  for (auto& [name, greatest] : writes)
    if (name == index) {
      greatest = std::max(greatest, seq);
      return;
    }
  writes.emplace_back(index, seq);
}

// A query parameter that is true when given bare or as "true".
bool switch_of(const ApiRequest& request, const std::string& name) {
  const auto value = param(request, name);
  if (!value || *value == "false") return false;
  if (value->empty() || *value == "true") return true;
  throw std::invalid_argument("Failed to parse value [" + *value + "] as only [true] or [false] are allowed.");
}

// The URL's q, a query in Lucene's syntax, as the query_string query Elasticsearch reads it as, with df,
// default_operator, lenient and analyze_wildcard; none without q.
std::optional<json::value> q_query(const ApiRequest& request) {
  const auto q = param(request, "q");
  if (!q) return std::nullopt;
  json::object options{{"query", json::value(std::string_view(*q))}};
  for (const auto& [name, key] :
       {std::pair{"df", "default_field"}, {"default_operator", "default_operator"}, {"lenient", "lenient"}, {"analyze_wildcard", "analyze_wildcard"}})
    if (const auto value = param(request, name)) options[key] = json::value(std::string_view(*value));
  return json::value(json::object{{"query_string", std::move(options)}});
}

json::array list_of(std::string_view text) {
  json::array out;
  while (!text.empty()) {
    const auto comma = text.find(',');
    if (const auto item = text.substr(0, comma); !item.empty()) out.push_back(json::value(item));
    text = comma == std::string_view::npos ? std::string_view() : text.substr(comma + 1);
  }
  return out;
}

// The URL's _source, _source_includes and _source_excludes as a body's _source; none when it gives none of them.
std::optional<json::value> source_param(const ApiRequest& request) {
  const auto source = param(request, "_source");
  const auto includes = param(request, "_source_includes");
  const auto excludes = param(request, "_source_excludes");
  const auto whole = !source || source->empty() || *source == "true" || *source == "false";
  if (!includes && !excludes) {
    if (!source) return std::nullopt;
    return whole ? json::value(*source != "false") : json::value(list_of(*source));
  }
  json::object filter;
  if (includes)
    filter["includes"] = list_of(*includes);
  else if (!whole)
    filter["includes"] = list_of(*source);
  if (excludes) filter["excludes"] = list_of(*excludes);
  return json::value(std::move(filter));
}

// A stored document's source, filtered.
json::object source_json(std::string_view index, std::string_view id, const Stored& stored, const SourceFilter& filter) {
  const auto parsed = json::parse(stored.source, nullptr);
  if (!parsed || !parsed->is_object())
    throw std::runtime_error("the document [" + std::string(index) + "]/[" + std::string(id) + "] holds a source that is not a JSON object");
  return filter_source(parsed->as_object(), filter);
}

// A document as a get answers it.
json::object got_json(std::string_view index, std::string_view id, const std::optional<Stored>& stored, const SourceFilter& filter) {
  if (!stored) return json::object{{"_index", index}, {"_id", id}, {"found", false}};
  json::object out{
      {"_index", index}, {"_id", id}, {"_version", num(stored->version)}, {"_seq_no", num(stored->seq_no)}, {"_primary_term", num(stored->primary_term)},
      {"found", true}};
  if (filter.enabled) out["_source"] = source_json(index, id, *stored, filter);
  return out;
}

// A search's body with its URL parameters put in, as Elasticsearch lets them stand for the body's.
json::value search_body(const ApiRequest& request) {
  auto body = request.body.empty() ? json::value() : parse_body(request.body);
  const auto with = [&]() -> json::object& {
    if (body.is_null()) body = json::object{};
    object_of(body, "search");
    return body.as_object();
  };
  for (const auto* name : {"size", "from"})
    if (const auto value = param(request, name)) {
      const auto number = digits(*value);
      if (!number) throw std::invalid_argument("Failed to parse value [" + *value + "] of [" + name + "]");
      with()[name] = num(*number);
    }
  if (auto query = q_query(request)) with()["query"] = std::move(*query);
  if (const auto value = param(request, "sort")) {
    json::array keys;
    for (const auto& item : list_of(*value)) {
      const std::string_view text = item.as_string();
      const auto colon = text.rfind(':');
      if (colon == std::string_view::npos)
        keys.push_back(item);
      else
        keys.push_back(json::object{{text.substr(0, colon), text.substr(colon + 1)}});
    }
    with()["sort"] = std::move(keys);
  }
  for (const auto* name : {"seq_no_primary_term", "version"})
    if (param(request, name)) with()[name] = switch_of(request, name);
  if (auto source = source_param(request)) with()["_source"] = std::move(*source);
  return body;
}

}  // namespace

void Api::handle(const ApiRequest& request, Respond respond) {
  const Respond answer_with = request.method == Verb::head ? Respond([respond](ApiReply reply) {
    reply.body.reset();
    reply.text.reset();
    respond(std::move(reply));
  })
                                                           : respond;
  // A node never founded that holds no store serves nothing (docs/cluster.md, "Founding and waiting").
  if (const auto standing = _cluster.standing(); !standing.founded && !standing.holds_stores) {
    answer_with(blocked_reply("not_founded", "waiting for the cluster"));
    return;
  }
  try {
    route(request, answer_with);
  } catch (const std::exception&) {
    answer_with(failure_reply(classify()));
  }
}

void Api::tick(std::int64_t now_ms) {
  std::vector<Wait> done;
  for (auto at = _waits.begin(); at != _waits.end();) {
    if (!at->deadline) at->deadline = now_ms + _options.refresh_wait_ms;
    auto ready = now_ms >= *at->deadline;
    if (!ready) {
      try {
        ready = landed(at->writes);
      } catch (const std::exception&) {
      }
    }
    if (ready) {
      done.push_back(std::move(*at));
      at = _waits.erase(at);
    } else {
      ++at;
    }
  }
  std::vector<std::pair<Respond, ApiReply>> told;
  for (auto at = _health_waits.begin(); at != _health_waits.end();) {
    if (!at->deadline) at->deadline = now_ms + at->ask.timeout_ms;
    const auto last = now_ms >= *at->deadline;
    std::optional<ApiReply> reply;
    if (last || now_ms >= at->next) {
      at->next = now_ms + kHealthEveryMs;
      try {
        reply = health(at->ask, last);
      } catch (const std::exception&) {
        if (last) reply = failure_reply(classify());
      }
    }
    if (reply) {
      told.emplace_back(std::move(at->respond), std::move(*reply));
      at = _health_waits.erase(at);
    } else {
      ++at;
    }
  }
  for (auto& wait : done) wait.respond(std::move(wait.reply));
  for (auto& [respond, reply] : told) respond(std::move(reply));
}

void Api::route(const ApiRequest& request, const Respond& respond) {
  const auto& segments = request.segments;
  const auto method = request.method;
  if (segments.empty()) {
    if (method == Verb::get || method == Verb::head) {
      allow(request, {});
      json::object version{{"number", kEsVersion},
                           {"build_flavor", "default"},
                           {"build_type", "fintand"},
                           {"build_hash", kVersion},
                           {"build_snapshot", false},
                           {"lucene_version", "9.11.1"},
                           {"minimum_wire_compatibility_version", "7.17.0"},
                           {"minimum_index_compatibility_version", "7.0.0"}};
      respond(answer(Status::ok, json::object{{"name", _options.node_name},
                                              {"cluster_name", _options.cluster_name},
                                              {"cluster_uuid", _options.cluster_uuid},
                                              {"version", std::move(version)},
                                              {"tagline", "Fintan, the full-text index, answering in Elasticsearch's words"}}));
      return;
    }
  } else if (segments.size() == 1 && segments[0] == "_mapping") {
    if (method == Verb::get) {
      allow(request, {"master_timeout", "local"});
      json::object out;
      for (const auto& name : _indexes.list())
        if (request.access.may_see(name)) out[name] = json::object{{"mappings", mapping_json(name)}};
      respond(answer(Status::ok, std::move(out)));
      return;
    }
  } else if (segments.size() == 1 && segments[0] == "_bulk") {
    if (method == Verb::post || method == Verb::put) {
      allow(request, {"refresh", "timeout", "wait_for_active_shards"});
      bulk(request, "", respond);
      return;
    }
  } else if (segments.size() == 1 && segments[0] == "_mget") {
    if (method == Verb::get || method == Verb::post) {
      mget(request, "", respond);
      return;
    }
  } else if (segments.size() <= 2 && (segments.back() == "_search" || segments.back() == "_count" || segments.back() == "_msearch") &&
             (segments.size() == 1 || segments[0] == "_all" || !segments[0].starts_with('_'))) {
    if (method == Verb::get || method == Verb::post) {
      search_request(request, segments.size() == 1 ? std::string_view() : std::string_view(segments[0]), segments.back(), respond);
      return;
    }
  } else if (segments.size() == 1 && segments[0] == "_refresh") {
    if (method == Verb::get || method == Verb::post) {
      allow(request, {});
      auto names = _indexes.list();
      std::erase_if(names, [&](const std::string& name) { return !may_refresh(request.access, name); });
      refresh(request, names, respond);
      return;
    }
  } else if (segments[0] == "_cluster") {
    if (method == Verb::get && (segments.size() == 2 || segments.size() == 3) && segments[1] == "health") {
      health_request(request, respond);
      return;
    }
  } else if (segments[0] == "_cat") {
    if (method == Verb::get && cat_request(request, respond)) return;
  } else if (segments[0] == "_security") {
    if (security_request(request, respond)) return;
  } else if (!segments[0].starts_with('_')) {
    if (segments.size() == 1 ? index_request(request, respond) : document_request(request, respond)) return;
  }
  respond(answer(Status::bad_request, json::object{{"error", "no handler found for uri [" + path_of(request) + "] and method [" +
                                                                 std::string(boost::beast::http::to_string(method)) + "]"},
                                                   {"status", 400}}));
}

bool Api::security_request(const ApiRequest& request, const Respond& respond) {
  if (!request.access.administers())
    throw Refusal(Status::forbidden, "security_exception",
                  "[" + path_of(request) + "] is an administrator's, and [" + request.access.subject() + "] is not one");
  const auto& segments = request.segments;
  if (segments.size() < 2 || segments.size() > 3 || segments[1] != "role") return false;
  if (segments.size() == 2) {
    if (request.method != Verb::get) return false;
    allow(request, {});
    json::object out;
    for (auto& [name, body] : _roles.list()) out[name] = std::move(body);
    respond(answer(Status::ok, std::move(out)));
    return true;
  }
  switch (request.method) {
    case Verb::get: {
      allow(request, {});
      json::object out;
      for (const auto& item : list_of(segments[2])) {
        const std::string name(item.as_string());
        if (auto body = _roles.get(name)) out[name] = std::move(*body);
      }
      const auto status = out.empty() ? Status::not_found : Status::ok;
      respond(answer(status, std::move(out)));
      return true;
    }
    case Verb::put:
    case Verb::post: {
      allow(request, {"refresh"});
      const auto created = _roles.put(segments[2], parse_body(request.body));
      respond(answer(Status::ok, json::object{{"role", json::object{{"created", created}}}}));
      return true;
    }
    case Verb::delete_: {
      allow(request, {"refresh"});
      const auto found = _roles.remove(segments[2]);
      respond(answer(found ? Status::ok : Status::not_found, json::object{{"found", found}}));
      return true;
    }
    default:
      return false;
  }
}

bool Api::index_request(const ApiRequest& request, const Respond& respond) {
  const auto& name = request.segments[0];
  switch (request.method) {
    case Verb::put: {
      require(request.access, Privilege::manage, name);
      allow(request, {"timeout", "master_timeout", "wait_for_active_shards"});
      if (forward(request, name, respond)) return true;
      auto shards = _options.shards;
      Mapping mapping;
      if (!request.body.empty()) {
        const auto body = parse_body(request.body);
        for (const auto& [key, value] : object_of(body, "create index")) {
          if (key == "settings")
            read_settings(object_of(value, "settings"), "", shards);
          else if (key == "mappings")
            mapping = parse_mapping(value);
          else if (key == "aliases")
            throw std::invalid_argument("fintand keeps no aliases");
          else
            throw std::invalid_argument("unknown key [" + std::string(key) + "] for create index");
        }
      }
      create_index(name, mapping, shards);
      respond(answer(Status::ok, json::object{{"acknowledged", true}, {"shards_acknowledged", true}, {"index", name}}));
      return true;
    }
    case Verb::get: {
      require_sight(request.access, name);
      allow(request, {"master_timeout", "local"});
      const auto status = _indexes.status(name);
      if (!status) throw index_missing(name);
      json::object settings{{"number_of_shards", std::to_string(status->shards.size())},
                            {"number_of_replicas", std::to_string(_options.copies - 1)},
                            {"provided_name", name}};  // the cluster's copies (storage.copies): an index has no count of its own
      respond(answer(Status::ok, json::object{{name, json::object{{"aliases", json::object{}},
                                                                  {"mappings", mapping_json(name)},
                                                                  {"settings", json::object{{"index", std::move(settings)}}}}}}));
      return true;
    }
    case Verb::head:
      require_sight(request.access, name);
      allow(request, {"master_timeout", "local"});
      respond(ApiReply{.status = _indexes.schema(name) ? Status::ok : Status::not_found, .body = std::nullopt});
      return true;
    case Verb::delete_:
      require(request.access, Privilege::manage, name);
      allow(request, {"timeout", "master_timeout"});
      if (forward(request, name, respond)) return true;
      drop_index(name);
      respond(answer(Status::ok, json::object{{"acknowledged", true}}));
      return true;
    default:
      return false;
  }
}

bool Api::document_request(const ApiRequest& request, const Respond& respond) {
  const auto& segments = request.segments;
  const auto& index = segments[0];
  const auto& kind = segments[1];
  const auto method = request.method;
  if (segments.size() == 2) {
    if (kind == "_doc" && method == Verb::post) {
      index_document(request, respond, _new_id(), true);
      return true;
    }
    if (kind == "_mapping" && method == Verb::get) {
      require_sight(request.access, index);
      allow(request, {"master_timeout", "local"});
      if (!_indexes.schema(index)) throw index_missing(index);
      respond(answer(Status::ok, json::object{{index, json::object{{"mappings", mapping_json(index)}}}}));
      return true;
    }
    if (kind == "_mapping" && (method == Verb::put || method == Verb::post)) {
      put_mapping(request, respond);
      return true;
    }
    if (kind == "_refresh" && (method == Verb::get || method == Verb::post)) {
      if (!may_refresh(request.access, index)) throw forbidden(request.access, "write or manage", index);
      allow(request, {});
      if (forward_to(owner_of(request, index), request, respond)) return true;
      if (!_indexes.schema(index)) throw index_missing(index);
      refresh(request, {index}, respond);
      return true;
    }
    if (kind == "_mget" && (method == Verb::get || method == Verb::post)) {
      mget(request, index, respond);
      return true;
    }
    if (kind == "_bulk" && (method == Verb::post || method == Verb::put)) {
      allow(request, {"refresh", "timeout", "wait_for_active_shards"});
      bulk(request, index, respond);
      return true;
    }
    return false;
  }
  if (segments.size() != 3) return false;
  const auto& id = segments[2];
  if ((kind == "_doc" || kind == "_create") && (method == Verb::put || method == Verb::post)) {
    index_document(request, respond, id, kind == "_create");
    return true;
  }
  if ((kind == "_doc" || kind == "_source") && (method == Verb::get || method == Verb::head)) {
    get_document(request, respond, id, kind == "_source");
    return true;
  }
  if (kind == "_doc" && method == Verb::delete_) {
    delete_document(request, respond, id);
    return true;
  }
  if (kind == "_update" && method == Verb::post) {
    update_document(request, respond, id);
    return true;
  }
  return false;
}

namespace {

// A request's refresh parameter.
std::optional<std::string> refresh_param(const ApiRequest& request) {
  auto mode = param(request, "refresh");
  if (mode && !mode->empty() && *mode != "true" && *mode != "false" && *mode != "wait_for")
    throw std::invalid_argument("Unknown value for refresh: [" + *mode + "].");
  return mode;
}

}  // namespace

void Api::index_document(const ApiRequest& request, const Respond& respond, const std::string& id, bool create) {
  require(request.access, Privilege::write, request.segments[0]);
  allow(request, {"refresh", "op_type", "if_seq_no", "if_primary_term", "timeout", "wait_for_active_shards"});
  auto expect = expect_of(request);
  const auto mode = refresh_param(request);
  if (const auto op = param(request, "op_type")) {
    if (*op == "create")
      expect.create = true;
    else if (*op != "index")
      throw std::invalid_argument("opType must be 'create' or 'index', found: [" + *op + "]");
  }
  if (create) expect.create = true;
  const auto& index = request.segments[0];
  if (forward(request, index, respond)) return;
  const auto source = parse_body(request.body);
  std::optional<Mapping> mapping;
  admit(request.access, index, source, mapping);
  auto outcome = wrote(index, id, _documents.put(index, id, request.body, expect));
  const auto refresh = !mode || *mode == "false" ? Refresh::none : *mode == "wait_for" ? Refresh::wait : Refresh::forced;
  if (refresh == Refresh::forced) outcome.body["forced_refresh"] = true;
  finish(answer(outcome.status, std::move(outcome.body)), refresh, outcome.seq ? Writes{{index, *outcome.seq}} : Writes{}, respond);
}

void Api::get_document(const ApiRequest& request, const Respond& respond, const std::string& id, bool source_only) {
  require(request.access, Privilege::read, request.segments[0]);
  allow(request, {"_source", "_source_includes", "_source_excludes", "realtime", "preference", "refresh"});
  const auto wanted = source_param(request);
  const auto filter = wanted ? parse_source(*wanted) : SourceFilter{};
  const auto& index = request.segments[0];
  if (!_indexes.schema(index)) throw index_missing(index);
  const auto stored = _documents.get(index, id);
  if (source_only) {
    if (!stored) throw Refusal(Status::not_found, "resource_not_found_exception", "Document not found [" + index + "]/[" + id + "]");
    respond(answer(Status::ok, source_json(index, id, *stored, filter)));
    return;
  }
  respond(answer(stored ? Status::ok : Status::not_found, got_json(index, id, stored, filter)));
}

struct Api::Mget {
  struct Doc {
    std::string index, id;
    SourceFilter source;
  };
  std::vector<Doc> docs;
  json::array found;  // those read so far, in order
  Access access;
  Respond respond;
  Held held;  // what it holds of Api::_held: its caller's alone, so `callers` has one entry at most
};

void Api::mget(const ApiRequest& request, const std::string& default_index, const Respond& respond) {
  allow(request, {"_source", "_source_includes", "_source_excludes", "realtime", "preference", "refresh"});
  const auto run = std::make_shared<Mget>();
  run->access = request.access;
  run->respond = respond;
  const auto wanted = source_param(request);
  const auto filter = wanted ? parse_source(*wanted) : SourceFilter{};
  const auto id_of = [](const json::value& value) {
    if (value.is_string()) return std::string(value.as_string());
    if (value.is_int64() || value.is_uint64()) return text_of(value);
    throw Refusal(Status::bad_request, "parsing_exception", "an _mget's id is a string or a whole number");
  };
  std::string wrong;
  std::size_t faults = 0;
  const auto add = [&](Mget::Doc doc) {
    const auto at = std::to_string(run->docs.size());
    if (run->docs.size() == _options.bulk_items) throw std::invalid_argument("An _mget takes at most " + std::to_string(_options.bulk_items) + " documents");
    for (const auto& [name, value] : {std::pair<std::string, const std::string&>{"index", doc.index}, {"id", doc.id}})
      if (value.empty()) wrong += " " + std::to_string(++faults) + ": " + name + " is missing for doc " + at + ";";
    run->docs.push_back(std::move(doc));
  };
  const auto body = parse_body(request.body);
  for (const auto& [key, value] : object_of(body, "_mget")) {
    if ((key != "docs" && key != "ids") || !value.is_array())
      throw Refusal(Status::bad_request, "parsing_exception", "an _mget takes [docs] and [ids], each a list, not [" + std::string(key) + "]");
    for (const auto& entry : value.as_array()) {
      if (key == "ids") {
        add({default_index, id_of(entry), filter});
        continue;
      }
      Mget::Doc doc{default_index, "", filter};
      for (const auto& [name, given] : object_of(entry, "an _mget's doc")) {
        if (name == "_index" && given.is_string())
          doc.index = std::string(given.as_string());
        else if (name == "_id")
          doc.id = id_of(given);
        else if (name == "_source")
          doc.source = parse_source(given);
        else
          throw Refusal(Status::bad_request, "parsing_exception", "an _mget's doc takes [_index], [_id] and [_source], not [" + std::string(name) + "]");
      }
      add(std::move(doc));
    }
  }
  if (run->docs.empty()) wrong = " 1: no documents to get;";
  if (!wrong.empty()) throw Refusal(Status::bad_request, "action_request_validation_exception", "Validation Failed:" + wrong);
  go_on(run);
}

void Api::go_on(const std::shared_ptr<Mget>& run) {
  auto& [docs, found, access, respond, held] = *run;
  const auto turn = std::max<std::size_t>(_options.bulk_turn, 1);
  bool over = false;
  for (const auto end = found.size() + std::min(turn, docs.size() - found.size()); found.size() < end && !over;) {
    const auto& [index, id, source] = docs[found.size()];
    try {
      require(access, Privilege::read, index);
      if (!_indexes.schema(index)) throw index_missing(index);
      const auto stored = _documents.get(index, id);
      // Its answer at most: the source filtered is no longer than the source.
      const auto bytes = kAnswerFrame + (stored && source.enabled ? stored->source.size() : 0);
      if (!hold(_held, held, {_options.answer_bytes_caller, _options.answer_bytes_index, _options.answer_bytes_node}, access.subject(), index, bytes)) {
        over = true;
        continue;
      }
      found.push_back(got_json(index, id, stored, source));
    } catch (const std::exception&) {
      auto failed = failure_reply(classify());
      found.push_back(json::object{{"_index", index}, {"_id", id}, {"error", std::move(failed.body->as_object().at("error"))}});
    }
  }
  if (over) {
    let_go(_held, held);
    respond(failure_reply({Status::too_many_requests, "circuit_breaking_exception",
                           "[in_flight_requests] Data too large: the _mget's answer would pass a bound of answer_bytes_caller, answer_bytes_index or "
                           "answer_bytes_node"}));
    return;
  }
  if (found.size() < docs.size()) {
    _later([this, run] { go_on(run); });
    return;
  }
  let_go(_held, held);
  respond(answer(Status::ok, json::object{{"docs", std::move(found)}}));
}

bool Api::hold(Held& all, Held& own, const Bounds& bounds, const std::string& caller, const std::string& index, std::uint64_t bytes) {
  const auto at = [](const std::map<std::string, std::uint64_t, std::less<>>& held, std::string_view key) {
    const auto found = held.find(key);
    return found == held.end() ? std::uint64_t{0} : found->second;
  };
  if (at(all.callers, caller) + bytes > bounds.caller || at(all.indexes, index) + bytes > bounds.index || all.node + bytes > bounds.node) return false;
  for (auto* held : {&all, &own}) {
    held->callers[caller] += bytes;
    held->indexes[index] += bytes;
    held->node += bytes;
  }
  return true;
}

void Api::let_go(Held& all, Held& own) {
  const auto take = [](std::map<std::string, std::uint64_t, std::less<>>& from, const std::map<std::string, std::uint64_t, std::less<>>& held) {
    for (const auto& [key, bytes] : held) {
      const auto found = from.find(key);
      if ((found->second -= bytes) == 0) from.erase(found);
    }
  };
  take(all.callers, own.callers);
  take(all.indexes, own.indexes);
  all.node -= own.node;
  own = {};
}

void Api::delete_document(const ApiRequest& request, const Respond& respond, const std::string& id) {
  require(request.access, Privilege::write, request.segments[0]);
  allow(request, {"refresh", "if_seq_no", "if_primary_term", "timeout", "wait_for_active_shards"});
  const auto expect = expect_of(request);
  const auto mode = refresh_param(request);
  const auto& index = request.segments[0];
  if (forward(request, index, respond)) return;
  if (!_indexes.schema(index)) throw index_missing(index);
  auto outcome = wrote(index, id, _documents.remove(index, id, expect));
  const auto refresh = !mode || *mode == "false" ? Refresh::none : *mode == "wait_for" ? Refresh::wait : Refresh::forced;
  if (refresh == Refresh::forced && outcome.seq) outcome.body["forced_refresh"] = true;
  finish(answer(outcome.status, std::move(outcome.body)), refresh, outcome.seq ? Writes{{index, *outcome.seq}} : Writes{}, respond);
}

void Api::update_document(const ApiRequest& request, const Respond& respond, const std::string& id) {
  require(request.access, Privilege::write, request.segments[0]);
  allow(request, {"refresh", "if_seq_no", "if_primary_term", "timeout", "wait_for_active_shards", "retry_on_conflict"});
  const auto expect = expect_of(request);
  const auto mode = refresh_param(request);
  const auto& index = request.segments[0];
  if (forward(request, index, respond)) return;
  auto outcome = update(request.access, index, id, parse_body(request.body), expect);
  const auto refresh = !mode || *mode == "false" ? Refresh::none : *mode == "wait_for" ? Refresh::wait : Refresh::forced;
  if (refresh == Refresh::forced && outcome.seq) outcome.body["forced_refresh"] = true;
  finish(answer(outcome.status, std::move(outcome.body)), refresh, outcome.seq ? Writes{{index, *outcome.seq}} : Writes{}, respond);
}

void Api::put_mapping(const ApiRequest& request, const Respond& respond) {
  require(request.access, Privilege::manage, request.segments[0]);
  allow(request, {"timeout", "master_timeout"});
  const auto& index = request.segments[0];
  if (forward(request, index, respond)) return;
  if (!_indexes.schema(index)) throw index_missing(index);
  const auto body = parse_body(request.body);
  object_of(body, "put mapping");
  const auto update = parse_mapping(body);
  const auto standing = _mappings.get(index).value_or(Mapping{});
  const auto merged = merge(standing, update);
  if (merged != standing) {
    _documents.claim(index);
    const auto evolved = _indexes.evolve(index, fields_of(merged));
    if (!evolved) throw index_missing(index);
    _mappings.put(index, evolved->version(), merged);
  }
  respond(answer(Status::ok, json::object{{"acknowledged", true}}));
}

std::optional<std::string> Api::owner_of(const ApiRequest& request, const std::string& index) {
  if (request.forwarded) return std::nullopt;
  try {
    index::check_index_name(index);
  } catch (const std::invalid_argument&) {
    return std::nullopt;  // nobody's: refused here, as its request says
  }
  return _owners.elsewhere(index);
}

std::optional<std::string> Api::writer_of(const ApiRequest& request, const std::string& index) {
  if (auto node = owner_of(request, index)) return node;
  if (request.forwarded) return std::nullopt;
  // This node's view of the owners may not yet hold the owner's lease (Dagda reads wait on nothing). Taking the index
  // asks the cluster: refused, the store names the holder, and a holder this node cannot reach is none.
  try {
    _documents.claim(index);
  } catch (const NotOwner& e) {
    if (e.holder()) return _owners.node_of(*e.holder());
  } catch (const std::exception&) {
    // Not taken: the write here meets the same, and answers it.
  }
  return std::nullopt;
}

bool Api::forward(const ApiRequest& request, const std::string& index, const Respond& respond) {
  return forward_to(writer_of(request, index), request, respond);
}

bool Api::forward_to(const std::optional<std::string>& node, const ApiRequest& request, const Respond& respond) {
  if (!node) return false;
  _owners.ask(*node, request, [respond](OwnerAnswer got) { respond(got.reply ? std::move(*got.reply) : failure_reply(silent(got.why))); });
  return true;
}

void Api::refresh(const ApiRequest& request, const std::vector<std::string>& names, const Respond& respond) {
  struct Gather {
    std::size_t left;
    std::uint64_t shards;
    std::uint64_t failed;
  };
  std::uint64_t shards = 0;
  Writes writes;
  std::map<std::string, std::uint64_t> others;  // each other owner, and its indexes' shards
  for (const auto& name : names) {
    const auto status = _indexes.status(name);
    const auto count = status ? status->shards.size() : 0;
    shards += count;
    if (const auto node = owner_of(request, name))
      others[*node] += count;
    else if (const auto last = _last.find(name); last != _last.end())
      writes.emplace_back(name, last->second);
  }
  const auto gather = std::make_shared<Gather>(Gather{others.size() + 1, shards, 0});
  const auto settle = [gather, respond](std::uint64_t failed) {
    gather->failed += failed;
    if (--gather->left != 0) return;
    auto counts = shards_json(gather->shards);
    counts["successful"] = num(gather->shards - gather->failed);
    counts["failed"] = num(gather->failed);
    respond(answer(Status::ok, json::object{{"_shards", std::move(counts)}}));
  };
  // Each refreshes what it wrote, whatever else the caller may refresh.
  for (const auto& [node, count] : others)
    _owners.ask(node, request, [settle, count](OwnerAnswer got) { settle(got.reply && got.reply->status == Status::ok ? 0 : count); });
  finish(ApiReply{}, Refresh::wait, std::move(writes), [settle](ApiReply) { settle(0); });
}

namespace {

// A _bulk being answered from several nodes: its items in the order of its actions, those of nodes yet to answer null.
struct Gathered {
  struct Action {
    std::string kind, index, id;
  };
  std::vector<Action> actions;
  json::array items;
  std::size_t left;  // the parts not yet answered
  std::function<void(ApiReply)> respond;
  std::function<std::int64_t()> took;  // the _bulk's time so far

  void fail(std::size_t at, const Failure& failure) {
    const auto& action = actions[at];
    items[at] = json::object{{action.kind, json::object{{"_index", action.index},
                                                        {"_id", action.id},
                                                        {"status", code(failure.status)},
                                                        {"error", json::object{{"type", failure.type}, {"reason", failure.reason}}}}}};
  }

  // Another node's part: its items, or its failure for each of them.
  void take(const std::vector<std::size_t>& positions, OwnerAnswer got) {
    auto failure = silent(got.reply ? "its answer to a _bulk was not one" : got.why);
    if (got.reply && got.reply->body && got.reply->body->is_object()) {
      auto& body = got.reply->body->as_object();
      auto* given = body.if_contains("items");
      if (given != nullptr && given->is_array() && given->as_array().size() == positions.size()) {
        for (std::size_t at = 0; at < positions.size(); ++at) items[positions[at]] = std::move(given->as_array()[at]);
        return;
      }
      if (const auto* error = body.if_contains("error"); error != nullptr && error->is_object()) {
        const auto* type = error->as_object().if_contains("type");
        const auto* reason = error->as_object().if_contains("reason");
        if (type != nullptr && type->is_string() && reason != nullptr && reason->is_string())
          failure = Failure{got.reply->status, std::string(type->as_string()), std::string(reason->as_string())};
      }
    }
    for (const auto at : positions) fail(at, failure);
  }

  void settle() {
    if (--left != 0) return;
    const auto errors = std::any_of(items.begin(), items.end(), [](const json::value& item) {
      const auto& outcome = item.as_object().begin()->value();
      return outcome.is_object() && outcome.as_object().contains("error");
    });
    respond(answer(Status::ok, json::object{{"took", took()}, {"errors", errors}, {"items", std::move(items)}}));
  }
};

}  // namespace

struct Api::Bulk {
  struct Action {
    std::string_view line;
    std::string kind;
    std::string index;
    std::optional<std::string> id;
    Expect expect;
    std::string_view source;
  };
  std::string body;  // what the actions point into: the request does not outlive handle()
  std::vector<Action> actions;
  std::vector<std::size_t> here;  // those done on this node
  std::size_t next = 0;           // in `here`
  Access access;
  Refresh refresh = Refresh::none;
  Writes writes;
  std::shared_ptr<Gathered> gathered;
};

void Api::bulk(const ApiRequest& request, const std::string& default_index, const Respond& respond) {
  const auto start = _time.now();
  const auto run = std::make_shared<Bulk>();
  run->body = request.body;
  run->access = request.access;
  const auto mode = param(request, "refresh");
  run->refresh = !mode || *mode == "false" ? Refresh::none : Refresh::wait;
  auto& actions = run->actions;
  std::string_view rest = run->body;
  std::size_t line = 0;
  const auto next_line = [&]() -> std::optional<std::string_view> {
    while (!rest.empty()) {
      const auto end = rest.find('\n');
      const auto text = rest.substr(0, end);
      rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
      ++line;
      if (text.find_first_not_of(" \t\r") != std::string_view::npos) return text;
    }
    return std::nullopt;
  };
  while (const auto text = next_line()) {
    const auto at = std::to_string(line);
    const auto parsed = parse_body(*text);
    if (!parsed.is_object() || parsed.as_object().size() != 1)
      throw std::invalid_argument("Malformed action/metadata line [" + at + "], expected an object naming one action");
    const auto& [key, meta] = *parsed.as_object().begin();
    std::string kind(key);
    if (kind != "index" && kind != "create" && kind != "update" && kind != "delete")
      throw std::invalid_argument("Malformed action/metadata line [" + at + "], expected one of [create, delete, index, update] but found [" + kind + "]");
    if (!meta.is_object()) throw std::invalid_argument("Malformed action/metadata line [" + at + "], expected an object of its parameters");
    Bulk::Action action{*text, kind, default_index, std::nullopt, Expect{}, {}};
    for (const auto& [name, value] : meta.as_object()) {
      if (name == "_index" && value.is_string()) {
        action.index = std::string(value.as_string());
      } else if (name == "_id" && value.is_string()) {
        action.id = std::string(value.as_string());
      } else if ((name == "if_seq_no" || name == "if_primary_term") && (value.is_uint64() || (value.is_int64() && value.as_int64() >= 0))) {
        const auto number = value.is_uint64() ? value.as_uint64() : static_cast<std::uint64_t>(value.as_int64());
        (name == "if_seq_no" ? action.expect.if_seq_no : action.expect.if_primary_term) = number;
      } else {
        throw std::invalid_argument("Action/metadata line [" + at + "] contains an unknown parameter [" + std::string(name) + "]");
      }
    }
    check_expect(action.expect);
    if (kind != "delete") {
      const auto source = next_line();
      if (!source) throw std::invalid_argument("The action/metadata line [" + at + "] has no source line after it");
      action.source = *source;
    }
    if (actions.size() == _options.bulk_items) throw std::invalid_argument("A bulk request takes at most " + std::to_string(_options.bulk_items) + " actions");
    actions.push_back(std::move(action));
  }
  if (actions.empty()) throw Refusal(Status::bad_request, "action_request_validation_exception", "Validation Failed: 1: no requests added;");

  // Each action here, or with those of its index's owner. One its caller may not do is refused here.
  std::map<std::string, std::optional<std::string>> owners;
  std::map<std::string, std::vector<std::size_t>> others;
  for (std::size_t at = 0; at < actions.size(); ++at) {
    const auto& index = actions[at].index;
    auto found = owners.find(index);
    if (found == owners.end()) found = owners.emplace(index, request.access.may(Privilege::write, index) ? writer_of(request, index) : std::nullopt).first;
    if (found->second)
      others[*found->second].push_back(at);
    else
      run->here.push_back(at);
  }

  const auto gathered = std::make_shared<Gathered>();
  run->gathered = gathered;
  for (const auto& action : actions) gathered->actions.push_back({action.kind, action.index, action.id.value_or("")});
  gathered->items.resize(actions.size());
  gathered->left = others.size() + 1;
  gathered->respond = respond;
  gathered->took = [this, start] { return took(start); };
  for (const auto& [node, positions] : others) {
    ApiRequest part;
    part.method = request.method;
    part.segments = request.segments;
    part.query = request.query;
    part.access = request.access;
    for (const auto at : positions) {
      part.body.append(actions[at].line).append("\n");
      if (actions[at].kind != "delete") part.body.append(actions[at].source).append("\n");
    }
    _owners.ask(node, part, [gathered, positions](OwnerAnswer got) {
      gathered->take(positions, std::move(got));
      gathered->settle();
    });
  }

  go_on(run);
}

void Api::go_on(const std::shared_ptr<Bulk>& run) {
  auto& [body, actions, here, next, access, refresh, writes, gathered] = *run;
  // A turn's actions are written index by index, many to a commit, each index's in their order. All are written before
  // the turn ends: another request may change or drop their index before the next.
  struct Batch {
    std::vector<Edit> edits;
    std::vector<std::size_t> positions;  // each edit's action
    std::set<std::string> ids;
    std::deque<std::string> texts;  // the sources the edits made, kept for them
    std::optional<Mapping> mapping;
  };
  std::map<std::string, Batch> batches;
  const auto done = [&](std::size_t at, Outcome outcome) {
    outcome.body["status"] = code(outcome.status);
    if (outcome.seq) add_write(writes, actions[at].index, *outcome.seq);
    gathered->items[at] = json::object{{actions[at].kind, std::move(outcome.body)}};
  };
  const auto write = [&](const std::string& index, Batch& pending) {
    const auto batch = std::exchange(pending, Batch{});
    std::vector<Attempt> attempts;
    try {
      attempts = _documents.write(index, batch.edits);
    } catch (const std::exception&) {
      attempts.assign(batch.edits.size(), Attempt{std::nullopt, std::current_exception()});
    }
    for (std::size_t i = 0; i < attempts.size(); ++i) {
      try {
        if (attempts[i].failed) std::rethrow_exception(attempts[i].failed);
        done(batch.positions[i], wrote(index, batch.edits[i].id, *attempts[i].written));
      } catch (const std::exception&) {
        gathered->fail(batch.positions[i], classify());
      }
    }
  };
  const auto turn = std::clamp<std::size_t>(_options.bulk_turn, 1, DocumentStore::kWriteBatch);
  for (const auto end = next + std::min(turn, here.size() - next); next < end; ++next) {
    const auto at = here[next];
    auto& action = actions[at];
    auto& id = gathered->actions[at].id;
    try {
      if (action.index.empty()) throw Refusal(Status::bad_request, "action_request_validation_exception", "Validation Failed: 1: index is missing;");
      require(access, Privilege::write, action.index);
      auto& batch = batches[action.index];
      std::optional<std::string_view> source;
      if (action.kind == "index" || action.kind == "create") {
        if (!action.id) {
          id = _new_id();
          action.expect.create = true;
        }
        if (action.kind == "create") action.expect.create = true;
        admit(access, action.index, parse_body(action.source), batch.mapping);
        source = action.source;
      } else {
        if (!action.id) throw Refusal(Status::bad_request, "action_request_validation_exception", "Validation Failed: 1: id is missing;");
        if (action.kind == "update") {
          if (batch.ids.contains(id)) write(action.index, batch);  // it is made from what those before it wrote
          auto made = updated(action.index, id, parse_body(action.source), action.expect);
          if (made.answer) {
            done(at, std::move(*made.answer));
            continue;
          }
          admit(access, action.index, made.source, batch.mapping);
          action.expect = made.expect;
          source = batch.texts.emplace_back(text_of(made.source));
        } else if (!_indexes.schema(action.index)) {
          throw index_missing(action.index);
        }
      }
      batch.edits.push_back(Edit{id, source, action.expect});
      batch.positions.push_back(at);
      batch.ids.insert(id);
    } catch (const std::exception&) {
      gathered->fail(at, classify());
    }
  }
  for (auto& [index, batch] : batches) write(index, batch);
  if (next < here.size()) {
    _later([this, run] { go_on(run); });
    return;
  }
  finish(ApiReply{}, refresh, std::move(writes), [waiting = gathered](ApiReply) { waiting->settle(); });
}

void Api::create_index(const std::string& name, const Mapping& mapping, std::size_t shards) {
  check_name(name);
  const auto exists = [&] { return Refusal(Status::bad_request, "resource_already_exists_exception", "index [" + name + "] already exists"); };
  if (_indexes.schema(name)) throw exists();
  const schema::Schema schema(fields_of(mapping));
  _documents.claim(name);
  _documents.clear(name);
  if (!_indexes.create(name, schema, shards)) throw exists();
  _mappings.put(name, schema.version(), mapping);
  _last.erase(name);
}

void Api::drop_index(const std::string& name) {
  if (!_indexes.schema(name)) throw index_missing(name);
  _documents.claim(name);
  _indexes.drop(name);
  _documents.clear(name);
  _last.erase(name);
}

namespace {

// expand_wildcards: whether patterns find open indexes. fintand has none closed or hidden.
bool expands(const std::vector<std::string>& states) {
  auto open = false;
  for (const auto& state : states) {
    if (state != "open" && state != "all" && state != "closed" && state != "hidden" && state != "none")
      throw std::invalid_argument("No valid expand wildcard value [" + state + "]");
    open = state != "none" && (open || state == "open" || state == "all");
  }
  return open;
}

bool is_pattern(std::string_view name) { return name == "_all" || name.find('*') != std::string_view::npos; }

std::vector<std::string> names_in(std::string_view text) {
  std::vector<std::string> out;
  for (const auto& item : list_of(text)) out.emplace_back(item.as_string());
  return out;
}

// An _msearch header's strings: one, with commas between several, or a list of them.
std::vector<std::string> strings_of(const json::value& value, std::string_view key) {
  std::vector<std::string> out;
  const auto add = [&](const json::value& entry) {
    if (!entry.is_string()) throw std::invalid_argument("[" + std::string(key) + "] in an _msearch header is a string or a list of them");
    for (auto& name : names_in(entry.as_string())) out.push_back(std::move(name));
  };
  if (value.is_array())
    for (const auto& entry : value.as_array()) add(entry);
  else if (!value.is_null())
    add(value);
  return out;
}

bool header_flag(const json::value& value, std::string_view key) {
  if (value.is_bool()) return value.as_bool();
  if (value.is_string() && (value.as_string() == "true" || value.as_string() == "false")) return value.as_string() == "true";
  throw std::invalid_argument("[" + std::string(key) + "] in an _msearch header is true or false");
}

}  // namespace

bool Api::Target::one() const { return names.size() == 1 && !is_pattern(names[0]); }

void Api::search_request(const ApiRequest& request, std::string_view names, std::string_view kind, const Respond& respond) {
  Target target{.names = names_in(names)};
  target.ignore_unavailable = switch_of(request, "ignore_unavailable");
  if (param(request, "allow_no_indices")) target.allow_no_indices = switch_of(request, "allow_no_indices");
  if (const auto states = param(request, "expand_wildcards")) target.expand = expands(names_in(*states));
  if (kind == "_msearch") {
    msearch(request, target, respond);
    return;
  }
  if (kind == "_search") {
    allow(request, {"size",
                    "from",
                    "sort",
                    "_source",
                    "_source_includes",
                    "_source_excludes",
                    "q",
                    "df",
                    "default_operator",
                    "lenient",
                    "analyze_wildcard",
                    "typed_keys",
                    "rest_total_hits_as_int",
                    "track_total_hits",
                    "timeout",
                    "ignore_unavailable",
                    "allow_no_indices",
                    "expand_wildcards",
                    "preference",
                    "search_type",
                    "request_cache",
                    "ccs_minimize_roundtrips",
                    "batched_reduce_size",
                    "allow_partial_search_results",
                    "seq_no_primary_term",
                    "version"});
    const SearchOptions options{.typed_keys = switch_of(request, "typed_keys"),
                                .total_as_int = switch_of(request, "rest_total_hits_as_int"),
                                .partial = !param(request, "allow_partial_search_results") || switch_of(request, "allow_partial_search_results")};
    search(request.access, target, search_body(request), options, respond);
    return;
  }
  allow(request, {"q", "df", "default_operator", "lenient", "analyze_wildcard", "ignore_unavailable", "allow_no_indices", "expand_wildcards", "preference"});
  auto body = request.body.empty() ? json::value() : parse_body(request.body);
  if (auto query = q_query(request)) {
    if (body.is_null()) body = json::object{};
    object_of(body, "count");
    body.as_object()["query"] = std::move(*query);
  }
  count(request.access, target, body, respond);
}

std::vector<std::string> Api::expanded(const Target& target, const std::function<bool(const std::string&)>& visible,
                                       const std::function<bool(const std::string&)>& outright) {
  std::set<std::string> found;
  std::optional<std::vector<std::string>> standing;
  const auto expand = [&](std::string_view pattern) {
    if (!standing) {
      standing = target.expand ? _indexes.list() : std::vector<std::string>();
      std::erase_if(*standing, [&](const std::string& name) { return !visible(name); });
    }
    auto any = false;
    for (const auto& name : *standing)
      if (matches_index(pattern, name)) {
        found.insert(name);
        any = true;
      }
    if (!any && !target.allow_no_indices) throw index_missing(pattern == "*" ? "_all" : pattern);
  };
  if (target.names.empty()) expand("*");
  for (const std::string_view name : target.names) {
    if (standing && name.starts_with('-')) {
      std::erase_if(found, [&](const std::string& held) { return matches_index(name.substr(1), held); });
    } else if (is_pattern(name)) {
      expand(name == "_all" ? "*" : name);
    } else {
      std::string index(name);
      if (outright(index)) found.insert(std::move(index));
    }
  }
  if (found.empty() && !target.allow_no_indices) throw index_missing(target.names.empty() ? "_all" : target.names.front());
  return {found.begin(), found.end()};
}

std::vector<std::string> Api::resolve(const Access& access, const Target& target) {
  return expanded(
      target, [&](const std::string& name) { return access.may(Privilege::read, name); },
      [&](const std::string& name) {
        require(access, Privilege::read, name);
        check_name(name);
        if (_indexes.schema(name)) return true;
        if (!target.ignore_unavailable) throw index_missing(name);
        return false;
      });
}

std::vector<Api::Seen> Api::look(const Access& access, const Target& target, std::vector<std::string>& missing) {
  // Whether the index stands, and its status if that can be read.
  const auto read = [&](const std::string& name) -> std::pair<bool, std::optional<index::IndexStatus>> {
    try {
      auto status = _indexes.status(name);
      const auto stands = status.has_value();
      return {stands, std::move(status)};
    } catch (const store::Unavailable&) {
    } catch (const segment::FormatError&) {
    }
    return {true, std::nullopt};
  };
  const auto names = expanded(
      target, [&](const std::string& name) { return access.may_see(name); },
      [&](const std::string& name) {
        require_sight(access, name);
        check_name(name);
        const auto stands = read(name).first;
        if (!stands) missing.push_back(name);
        return stands;
      });
  std::vector<Seen> out;
  for (const auto& name : names)
    if (auto [stands, status] = read(name); stands) out.push_back({.name = name, .status = std::move(status)});
  return out;
}

namespace {

constexpr std::int64_t kLongestWaitMs = 24LL * 60 * 60 * 1000;

// A time as Elasticsearch writes one, "30s": a count and its unit, or 0 or -1 alone; never past kLongestWaitMs, as -1 is.
std::int64_t millis_of(const std::string& text, std::string_view name) {
  if (text == "0") return 0;
  if (text == "-1") return kLongestWaitMs;
  const auto end = std::min(text.find_first_not_of("0123456789"), text.size());
  const auto count = digits(std::string_view(text).substr(0, end));
  const auto unit = std::string_view(text).substr(end);
  for (const auto& [known, each] : {std::pair{"ms", 1LL}, {"s", 1000LL}, {"m", 60000LL}, {"h", 3600000LL}, {"d", 86400000LL}})
    if (count && unit == known) return *count > static_cast<std::uint64_t>(kLongestWaitMs / each) ? kLongestWaitMs : static_cast<std::int64_t>(*count) * each;
  throw std::invalid_argument("failed to parse setting [" + std::string(name) + "] with value [" + text + "] as a time value: unit is missing or unrecognized");
}

// wait_for_nodes: 3, >=3, <=3, >3, <3, or ge(3), le(3), gt(3), lt(3).
std::function<bool(std::size_t)> nodes_wanted(const std::string& text) {
  using Will = bool (*)(std::size_t, std::uint64_t);
  struct Form {
    std::string_view before, after;
    Will will;
  };
  constexpr Will ge = [](std::size_t have, std::uint64_t want) { return have >= want; };
  constexpr Will le = [](std::size_t have, std::uint64_t want) { return have <= want; };
  constexpr Will gt = [](std::size_t have, std::uint64_t want) { return have > want; };
  constexpr Will lt = [](std::size_t have, std::uint64_t want) { return have < want; };
  constexpr Will eq = [](std::size_t have, std::uint64_t want) { return have == want; };
  for (const auto& form : {Form{">=", "", ge}, Form{"<=", "", le}, Form{">", "", gt}, Form{"<", "", lt}, Form{"ge(", ")", ge}, Form{"le(", ")", le},
                           Form{"gt(", ")", gt}, Form{"lt(", ")", lt}, Form{"", "", eq}}) {
    if (text.size() < form.before.size() + form.after.size() || !text.starts_with(form.before) || !text.ends_with(form.after)) continue;
    const auto want = digits(std::string_view(text).substr(form.before.size(), text.size() - form.before.size() - form.after.size()));
    if (want) return [will = form.will, want = *want](std::size_t have) { return will(have, want); };
  }
  throw std::invalid_argument("Failed to parse value [" + text + "] of [wait_for_nodes]: a count, with >=, <=, > or < before it or none");
}

// Health's colours, worst first: a request that waits for one is met by it or a better one.
enum Colour : int { kRed = 0, kYellow = 1, kGreen = 2 };

std::string_view colour(Colour of) { return of == kRed ? "red" : of == kYellow ? "yellow" : "green"; }

std::optional<Colour> colour_named(std::string_view name) {
  if (name == "red") return kRed;
  if (name == "yellow") return kYellow;
  if (name == "green") return kGreen;
  return std::nullopt;
}

// The copies of each shard: R wanted, and placed on as many active members as host DATA, R at most. One at least: an index
// whose status is read is held somewhere, its primary. Short of R, its replicas past the members are unassigned: yellow.
struct Copies {
  std::size_t wanted = 1;
  std::size_t placed = 1;

  std::size_t replicas() const { return wanted - 1; }
  std::size_t unplaced() const { return wanted - placed; }
  Colour readable() const { return placed < wanted ? kYellow : kGreen; }
};

Copies copies_over(const std::vector<ClusterNode>& nodes, std::size_t wanted) {
  const auto hosting = static_cast<std::size_t>(std::count_if(nodes.begin(), nodes.end(), [](const ClusterNode& node) { return node.hosts; }));
  return {.wanted = wanted, .placed = std::clamp<std::size_t>(hosting, 1, wanted)};
}

// Shards as _cluster/health counts them; an unreadable index, whose shards are not known, as one unassigned.
struct ShardCount {
  std::size_t primaries = 0;
  std::size_t active = 0;
  std::size_t unassigned = 0;

  // An index's shards: each a primary and its copies placed, or, unreadable, one unassigned.
  void add(const std::optional<index::IndexStatus>& status, const Copies& copies) {
    if (!status) {
      ++unassigned;
      return;
    }
    const auto shards = status->shards.size();
    primaries += shards;
    active += shards * copies.placed;
    unassigned += shards * copies.unplaced();
  }

  // Tenths of a percent.
  std::size_t active_permille() const { return active + unassigned == 0 ? 1000 : active * 1000 / (active + unassigned); }
};

json::object shard_fields(Colour status, const ShardCount& shards) {
  return json::object{
      {"status", colour(status)}, {"active_primary_shards", num(shards.primaries)}, {"active_shards", num(shards.active)}, {"relocating_shards", 0},
      {"initializing_shards", 0}, {"unassigned_shards", num(shards.unassigned)}};
}

}  // namespace

void Api::health_request(const ApiRequest& request, const Respond& respond) {
  allow(request, {"level", "timeout", "wait_for_status", "wait_for_nodes", "wait_for_active_shards", "wait_for_events", "wait_for_no_relocating_shards",
                  "wait_for_no_initializing_shards", "expand_wildcards", "local", "master_timeout"});
  HealthAsk ask;
  ask.access = request.access;
  if (request.segments.size() == 3) ask.target.names = names_in(request.segments[2]);
  if (const auto states = param(request, "expand_wildcards")) ask.target.expand = expands(names_in(*states));
  ask.level = param(request, "level").value_or("cluster");
  if (ask.level != "cluster" && ask.level != "indices" && ask.level != "shards")
    throw std::invalid_argument("level parameter must be one of [cluster] or [indices] or [shards] but was [" + ask.level + "]");
  if (const auto wanted = param(request, "wait_for_status")) {
    const auto named = colour_named(*wanted);
    if (!named) throw std::invalid_argument("unknown cluster health status [" + *wanted + "]");
    ask.colour = *named;
  }
  if (const auto wanted = param(request, "wait_for_nodes")) ask.nodes = nodes_wanted(*wanted);
  if (const auto wanted = param(request, "wait_for_active_shards")) {
    const auto count = digits(*wanted);
    if (!count && *wanted != "all") throw std::invalid_argument("cannot parse ActiveShardCount[" + *wanted + "]");
    ask.shards = static_cast<std::size_t>(count.value_or(0));
    if (!count) ask.colour = kGreen;  // all: every copy active
  }
  if (const auto given = param(request, "timeout")) ask.timeout_ms = millis_of(*given, "timeout");
  if (auto reply = health(ask, ask.timeout_ms == 0))
    respond(std::move(*reply));
  else
    _health_waits.push_back({.ask = std::move(ask), .respond = respond, .deadline = std::nullopt, .next = 0});
}

std::optional<ApiReply> Api::health(const HealthAsk& ask, bool last) {
  const auto nodes = _owners.nodes();
  const auto copies = copies_over(nodes, _options.copies);
  auto met = !ask.nodes || ask.nodes(nodes.size());
  if (!met && !last) return std::nullopt;
  std::vector<std::string> missing;
  const auto indexes = look(ask.access, ask.target, missing);
  ShardCount shards;
  auto worst = missing.empty() ? kGreen : kRed;
  json::object each;
  for (const auto& [name, status] : indexes) {
    const auto health = status ? copies.readable() : kRed;
    worst = std::min(worst, health);
    shards.add(status, copies);
    if (ask.level == "cluster") continue;
    ShardCount own;
    own.add(status, copies);
    auto entry = shard_fields(health, own);
    entry["number_of_shards"] = num(status ? status->shards.size() : 1);
    entry["number_of_replicas"] = num(copies.replicas());
    if (ask.level == "shards") {
      json::object listed;
      if (status)
        for (const auto& shard : status->shards) {
          auto fields = shard_fields(health, ShardCount{.primaries = 1, .active = copies.placed, .unassigned = copies.unplaced()});
          fields.erase("active_primary_shards");
          fields["primary_active"] = true;
          listed[std::to_string(shard.range.shard)] = std::move(fields);
        }
      entry["shards"] = std::move(listed);
    }
    each[name] = std::move(entry);
  }
  met = met && missing.empty() && worst >= ask.colour && shards.active >= ask.shards;
  if (!met && !last) return std::nullopt;
  auto out = shard_fields(worst, shards);
  out["cluster_name"] = _options.cluster_name;
  out["timed_out"] = !met;
  out["number_of_nodes"] = num(nodes.size());
  out["number_of_data_nodes"] = num(static_cast<std::size_t>(std::count_if(nodes.begin(), nodes.end(), [](const ClusterNode& node) { return node.hosts; })));
  for (const auto* none : {"delayed_unassigned_shards", "number_of_pending_tasks", "number_of_in_flight_fetch", "task_max_waiting_in_queue_millis"})
    out[none] = 0;
  out["active_shards_percent_as_number"] = static_cast<double>(shards.active_permille()) / 10;
  if (ask.level != "cluster") out["indices"] = std::move(each);
  return answer(met ? Status::ok : Status::request_timeout, std::move(out));
}

namespace {

// Each _cat table's columns, named as Elasticsearch names them; none for an endpoint fintand does not serve.
std::optional<std::vector<CatColumn>> cat_table(std::string_view kind) {
  using Kind = CatColumn::Kind;
  const auto text = [](std::string name, std::vector<std::string> aliases, std::string description) {
    return CatColumn{.name = std::move(name), .aliases = std::move(aliases), .description = std::move(description)};
  };
  const auto of = [&](Kind form, std::string name, std::vector<std::string> aliases, std::string description) {
    auto out = text(std::move(name), std::move(aliases), std::move(description));
    out.kind = form;
    return out;
  };
  const auto hidden = [](CatColumn column) {
    column.shown = false;
    return column;
  };
  const auto epoch = of(Kind::number, "epoch", {"t", "time"}, "seconds since 1970-01-01 00:00:00");
  const auto timestamp = text("timestamp", {"ts", "hms", "hhmmss"}, "time in HH:MM:SS");
  if (kind == "health")
    return std::vector{epoch,
                       timestamp,
                       text("cluster", {"cl"}, "cluster name"),
                       text("status", {"st"}, "health status"),
                       of(Kind::number, "node.total", {"nt", "nodeTotal"}, "total number of nodes"),
                       of(Kind::number, "node.data", {"nd", "nodeData"}, "number of nodes that can store data"),
                       of(Kind::number, "shards", {"sh", "shards.total", "shardsTotal"}, "total number of shards"),
                       of(Kind::number, "pri", {"p", "shards.primary", "shardsPrimary"}, "number of primary shards"),
                       of(Kind::number, "relo", {"r", "shards.relocating", "shardsRelocating"}, "number of relocating nodes"),
                       of(Kind::number, "init", {"i", "shards.initializing", "shardsInitializing"}, "number of initializing nodes"),
                       of(Kind::number, "unassign", {"u", "shards.unassigned", "shardsUnassigned"}, "number of unassigned shards"),
                       of(Kind::number, "pending_tasks", {"pt", "pendingTasks"}, "number of pending tasks"),
                       text("max_task_wait_time", {"mtwt", "maxTaskWaitTime"}, "wait time of longest task pending"),
                       text("active_shards_percent", {"asp", "activeShardsPercent"}, "active number of shards in percent")};
  if (kind == "indices")
    return std::vector{text("health", {"h"}, "current health status"),
                       text("status", {"s"}, "open/close status"),
                       text("index", {"i", "idx"}, "index name"),
                       text("uuid", {"id"}, "index uuid: which creation of the name it is"),
                       of(Kind::number, "pri", {"p", "shards.primary", "shardsPrimary"}, "number of primary shards"),
                       of(Kind::number, "rep", {"r", "shards.replica", "shardsReplica"}, "number of replica shards"),
                       of(Kind::number, "docs.count", {"dc", "docsCount"}, "available docs"),
                       of(Kind::number, "docs.deleted", {"dd", "docsDeleted"}, "deleted docs"),
                       of(Kind::bytes, "store.size", {"ss", "storeSize"}, "store size of primaries & replicas"),
                       of(Kind::bytes, "pri.store.size", {}, "store size of primaries"),
                       of(Kind::bytes, "dataset.size", {}, "total size of dataset"),
                       hidden(of(Kind::number, "segments.count", {"sc", "segmentsCount"}, "number of segments"))};
  if (kind == "count") return std::vector{epoch, timestamp, of(Kind::number, "count", {"dc", "docs.count", "docsCount"}, "the document count")};
  if (kind == "shards")
    return std::vector{text("index", {"i", "idx"}, "index name"),
                       of(Kind::number, "shard", {"s", "sh"}, "shard name"),
                       text("prirep", {"p", "pr", "primaryOrReplica"}, "primary or replica"),
                       text("state", {"st"}, "shard state"),
                       of(Kind::number, "docs", {"d", "dc"}, "number of docs in shard"),
                       of(Kind::bytes, "store", {"sto"}, "store size of shard"),
                       of(Kind::bytes, "dataset", {}, "total size of dataset"),
                       text("ip", {}, "ip of the node that writes it, when this one does"),
                       hidden(text("id", {}, "id of the node that writes it, when this one does")),
                       text("node", {"n"}, "name of the node that writes it, when this one does"),
                       hidden(of(Kind::number, "segments.count", {"sc", "segmentsCount"}, "number of segments"))};
  if (kind == "nodes")
    return std::vector{hidden(text("id", {"nodeId"}, "unique node id")),
                       text("ip", {"i"}, "ip address"),
                       hidden(of(Kind::number, "port", {"po"}, "port other nodes reach it at")),
                       text("node.role", {"r", "role", "nodeRole"}, "d:data node"),
                       text("master", {"m"}, "*:current master; fintand has none"),
                       text("name", {"n"}, "node name; another node's id")};
  if (kind == "aliases")
    return std::vector{text("alias", {"a"}, "alias name"),
                       text("index", {"i", "idx"}, "index alias points to"),
                       text("filter", {"f", "fi"}, "filter"),
                       text("routing.index", {"ri", "routingIndex"}, "index routing"),
                       text("routing.search", {"rs", "routingSearch"}, "search routing"),
                       text("is_write_index", {"w", "isWriteIndex"}, "write index")};
  return std::nullopt;
}

constexpr std::string_view kCatEndpoints =
    "=^.^=\n/_cat/aliases\n/_cat/aliases/{alias}\n/_cat/count\n/_cat/count/{index}\n/_cat/health\n/_cat/indices\n/_cat/indices/{index}\n"
    "/_cat/nodes\n/_cat/shards\n/_cat/shards/{index}\n";

ApiReply text_answer(std::string text) { return ApiReply{.status = Status::ok, .body = std::nullopt, .text = std::move(text)}; }

// The time of day, UTC.
std::string clock_text(std::uint64_t seconds) {
  std::string out;
  for (const auto part : {seconds / 3600 % 24, seconds / 60 % 60, seconds % 60})
    out += (out.empty() ? "" : ":") + std::string(part < 10 ? "0" : "") + std::to_string(part);
  return out;
}

}  // namespace

bool Api::cat_request(const ApiRequest& request, const Respond& respond) {
  const auto& segments = request.segments;
  if (segments.size() == 1) {
    allow(request, {"help", "s"});
    respond(text_answer(std::string(kCatEndpoints)));
    return true;
  }
  const std::string_view kind = segments[1];
  auto columns = cat_table(kind);
  if (!columns || segments.size() > 3 || (segments.size() == 3 && (kind == "health" || kind == "nodes"))) return false;
  std::vector<std::string_view> names{"v", "h", "s", "help", "bytes", "format", "time", "local", "master_timeout"};
  if (kind == "health") names.push_back("ts");
  if (kind == "nodes") names.insert(names.end(), {"full_id", "include_unloaded_segments"});
  if (kind == "aliases") names.push_back("expand_wildcards");
  if (kind == "indices") names.insert(names.end(), {"health", "pri", "expand_wildcards", "include_unloaded_segments"});
  allow(request, names);
  CatTable table{.columns = std::move(*columns), .rows = {}};
  if (switch_of(request, "help")) {
    respond(text_answer(cat_help(table)));
    return true;
  }
  const auto format = param(request, "format").value_or(request.wants_json ? "json" : "text");
  if (format != "text" && format != "json") throw std::invalid_argument("[format] is text or json in fintand, and not [" + format + "]");
  if (kind == "health" && param(request, "ts") && !switch_of(request, "ts")) table.columns[0].shown = table.columns[1].shown = false;
  const CatOptions options{.headings = switch_of(request, "v"),
                           .columns = cat_columns(param(request, "h").value_or("")),
                           .sort = cat_sort(param(request, "s").value_or("")),
                           .bytes = param(request, "bytes").value_or("")};
  table.rows = cat_rows(request, kind, segments.size() == 3 ? std::string_view(segments[2]) : std::string_view());
  respond(format == "json" ? answer(Status::ok, cat_json(table, options)) : text_answer(cat_text(table, options)));
  return true;
}

std::vector<std::vector<CatCell>> Api::cat_rows(const ApiRequest& request, std::string_view kind, std::string_view names) {
  using Row = std::vector<CatCell>;
  const auto count = [](std::size_t value) { return CatCell(static_cast<std::uint64_t>(value)); };
  const auto zero = count(0);
  const CatCell blank, dash = std::string("-");
  const auto seconds = _wall.unix_ms() / 1000;
  std::vector<Row> rows;
  if (kind == "aliases") return rows;
  if (kind == "nodes") {
    for (const auto& node : _owners.nodes())
      rows.push_back({switch_of(request, "full_id") ? node.id : node.id.substr(0, 4), node.host, std::uint64_t{node.port}, std::string("d"), dash,
                      node.here ? _options.node_name : node.id});
    return rows;
  }

  Target target{.names = names_in(names)};
  if (const auto states = param(request, "expand_wildcards")) target.expand = expands(names_in(*states));
  std::vector<std::string> missing;
  const auto indexes = look(request.access, target, missing);
  if (!missing.empty()) throw index_missing(missing.front());

  if (kind == "health") {
    const auto members = _owners.nodes();
    const auto copies = copies_over(members, _options.copies);
    ShardCount shards;
    auto worst = kGreen;
    for (const auto& index : indexes) {
      shards.add(index.status, copies);
      worst = std::min(worst, index.status ? copies.readable() : kRed);
    }
    const auto nodes = count(members.size());
    const auto data = count(static_cast<std::size_t>(std::count_if(members.begin(), members.end(), [](const ClusterNode& node) { return node.hosts; })));
    const auto permille = shards.active_permille();
    rows.push_back({seconds, clock_text(seconds), _options.cluster_name, std::string(colour(worst)), nodes, data, count(shards.active), count(shards.primaries),
                    zero, zero, count(shards.unassigned), zero, dash, std::to_string(permille / 10) + "." + std::to_string(permille % 10) + "%"});
  } else if (kind == "count") {
    std::uint64_t total = 0;
    for (const auto& index : indexes) {
      // A count that leaves an index out would be taken for the whole.
      if (!index.status) throw store::Unavailable("the index [" + index.name + "] cannot be read, so its documents cannot be counted");
      total += index.status->documents;
    }
    rows.push_back({seconds, clock_text(seconds), total});
  } else if (kind == "indices") {
    const auto wanted = param(request, "health");
    if (wanted && !colour_named(*wanted)) throw std::invalid_argument("unknown cluster health status [" + *wanted + "]");
    const auto copies = copies_over(_owners.nodes(), _options.copies);
    for (const auto& [name, status] : indexes) {
      const auto health = colour(status ? copies.readable() : kRed);
      if (wanted && *wanted != health) continue;
      Row row{std::string(health), std::string("open"), name};
      if (status)
        row.insert(row.end(), {std::to_string(status->incarnation), count(status->shards.size()), count(copies.replicas()), status->documents, status->deleted,
                               status->bytes, status->bytes, status->bytes, count(status->segments)});
      row.resize(12);
      rows.push_back(std::move(row));
    }
  } else if (kind == "shards") {
    const auto nodes = _owners.nodes();
    const auto here = std::find_if(nodes.begin(), nodes.end(), [](const ClusterNode& node) { return node.here; });
    for (const auto& [name, status] : indexes) {
      if (!status) {
        Row row{name, blank, std::string("p"), std::string("UNASSIGNED")};
        row.resize(11);
        rows.push_back(std::move(row));
        continue;
      }
      for (const auto& shard : status->shards) {
        Row row{name,
                std::uint64_t{shard.range.shard},
                std::string("p"),
                std::string("STARTED"),
                shard.documents,
                shard.bytes,
                shard.bytes,
                blank,
                blank,
                blank,
                count(shard.segments)};
        if (shard.written_here && here != nodes.end()) {
          row[7] = here->host;
          row[8] = here->id;
          row[9] = _options.node_name;
        }
        rows.push_back(std::move(row));
      }
    }
  }
  return rows;
}

void Api::ask(std::vector<Question> questions, std::function<ApiReply(Answers)> reply, const Respond& respond) {
  struct Running {
    std::vector<std::string> names;
    std::vector<IndexAnswer> answers;
    std::size_t left = 0;
    std::function<ApiReply(Answers)> reply;
    Respond respond;

    ApiReply settled() {
      Answers out;
      for (std::size_t at = 0; at < answers.size(); ++at) {
        auto& got = answers[at];
        if (got.error) std::rethrow_exception(got.error);
        if (!got.results) throw index_missing(names[at]);
        out.results.push_back(std::move(*got.results));
        out.shards += got.shards;
        for (const auto& failed : got.failed)
          out.failures.push_back(json::object{{"shard", num(failed.shard)},
                                              {"index", names[at]},
                                              {"node", failed.node},
                                              {"reason", json::object{{"type", "unavailable_shards_exception"}, {"reason", failed.why}}}});
      }
      return reply(std::move(out));
    }

    void finish() {
      std::optional<ApiReply> out;
      try {
        out = settled();
      } catch (const std::exception&) {
        out = failure_reply(classify());
      }
      respond(std::move(*out));
    }
  };
  const auto run = std::make_shared<Running>();
  for (const auto& question : questions) run->names.push_back(question.index);
  run->answers.resize(questions.size());
  run->left = questions.size();
  run->reply = std::move(reply);
  run->respond = respond;
  if (questions.empty()) {
    run->finish();
    return;
  }
  for (std::size_t at = 0; at < questions.size(); ++at) {
    _scatter.search(questions[at].index, std::move(questions[at].request), [run, at](IndexAnswer got) {
      run->answers[at] = std::move(got);
      if (--run->left == 0) run->finish();
    });
  }
}

struct Api::Msearch {
  Access access;
  Target target;  // a search's own header is read over it
  SearchOptions options;
  std::string body;
  std::vector<std::string_view> lines;  // of `body`
  std::size_t at = 0;                   // the next search's header
  bool going = false;                   // go_on is running, and takes the next search itself
  json::array responses;
  Respond respond;
  Held held;          // its pages, held until it is answered
  bool over = false;  // a page passed a bound: it is refused whole
  dannan::contract::TimePoint start;
};

void Api::search(const Access& access, const Target& target, const json::value& body, const SearchOptions& options, const Respond& respond,
                 const std::shared_ptr<Msearch>& in) {
  const auto start = _time.now();
  const auto one = target.one();
  std::vector<SearchedIndex> parts;
  for (auto& index : resolve(access, target)) {
    const auto among = one ? std::nullopt : std::optional<std::string_view>(index);
    auto read = parse_search(body, _mappings.get(index).value_or(Mapping{}), among);
    parts.push_back({.index = std::move(index), .search = std::move(read), .results = {}});
  }
  // No index: the body is read all the same, so that one malformed is refused whatever stands.
  const auto none = parts.empty();
  if (none) parts.push_back({.index = "", .search = parse_search(body, Mapping{}, one ? std::nullopt : std::optional<std::string_view>("")), .results = {}});
  const auto from = parts.front().search.request.from, size = parts.front().search.request.size;
  std::vector<Question> questions;
  if (!none)
    for (auto& part : parts) {
      // Any of its first from + size hits may fall in the window.
      part.search.request.from = 0;
      part.search.request.size = from + size;
      questions.push_back({.index = part.index, .request = part.search.request});
    }
  ask(
      std::move(questions),
      [this, start, one, from, size, options, in, caller = access.subject(), parts = std::move(parts)](Answers got) mutable {
        if (!options.partial && !got.failures.empty())
          throw Refusal(Status::service_unavailable, "search_phase_execution_exception",
                        "Partial shards failure: " + std::to_string(got.failures.size()) + " of " + std::to_string(got.shards) + " shards did not answer");
        for (std::size_t at = 0; at < got.results.size(); ++at) parts[at].results = std::move(got.results[at]);
        // The page is held as it is built: by itself until it is answered, or as its _msearch's until that is.
        Held mine;
        auto& held = in ? in->held : mine;
        const auto hold_hit = [&](const std::string& index, std::uint64_t bytes) {
          if (hold(_searches_held, held, {_options.search_answer_bytes_caller, _options.search_answer_bytes_index, _options.search_answer_bytes_node}, caller,
                   index, kAnswerFrame + bytes))
            return;
          if (in) in->over = true;
          throw Refusal(
              Status::too_many_requests, "circuit_breaking_exception",
              "[in_flight_requests] Data too large: the search's answer would pass a bound of search_answer_bytes_caller, search_answer_bytes_index or "
              "search_answer_bytes_node");
        };
        try {
          auto reply = search_reply(
              parts, merge_results(parts, from, size), [&](std::string_view index, std::string_view id) { return _documents.get(index, id); }, _highlighters,
              ReplyOptions{.shards = got.shards,
                           .failures = std::move(got.failures),
                           .index_in_sort = !one,
                           .typed_keys = options.typed_keys,
                           .total_as_int = options.total_as_int,
                           .hold = hold_hit,
                           .took = took(start)});
          let_go(_searches_held, mine);
          return answer(Status::ok, std::move(reply));
        } catch (...) {
          let_go(_searches_held, mine);
          throw;
        }
      },
      respond);
}

void Api::count(const Access& access, const Target& target, const json::value& body, const Respond& respond) {
  const auto read = [&](const Mapping& mapping) {
    query::Request request;
    request.query = query::Query{query::MatchAll{}};
    request.size = 0;
    if (!body.is_null()) {
      for (const auto& [key, value] : object_of(body, "count")) {
        if (key != "query") throw EsError("parsing_exception", "request does not support [" + std::string(key) + "]");
        request.query = parse_query(value, mapping);
      }
    }
    return request;
  };
  std::vector<Question> questions;
  for (const auto& index : resolve(access, target)) questions.push_back({.index = index, .request = read(_mappings.get(index).value_or(Mapping{}))});
  if (questions.empty()) read(Mapping{});
  ask(
      std::move(questions),
      [](Answers got) {
        std::size_t total = 0;
        for (const auto& results : got.results) total += results.total;
        return answer(Status::ok, json::object{{"count", num(total)}, {"_shards", search_shards(got.shards, got.failures)}});
      },
      respond);
}

void Api::msearch(const ApiRequest& request, const Target& default_target, const Respond& respond) {
  allow(request, {"typed_keys", "rest_total_hits_as_int", "max_concurrent_searches", "max_concurrent_shard_requests", "search_type", "ccs_minimize_roundtrips",
                  "ignore_unavailable", "allow_no_indices", "expand_wildcards"});
  const auto run = std::make_shared<Msearch>();
  run->start = _time.now();
  run->access = request.access;
  run->target = default_target;
  run->options = {.typed_keys = switch_of(request, "typed_keys"), .total_as_int = switch_of(request, "rest_total_hits_as_int")};
  run->body = request.body;
  run->respond = respond;
  std::string_view rest = run->body;
  while (!rest.empty()) {
    const auto end = rest.find('\n');
    run->lines.push_back(rest.substr(0, end));
    rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
  }
  if (run->lines.empty()) throw Refusal(Status::bad_request, "action_request_validation_exception", "Validation Failed: 1: no requests added;");
  if (run->lines.size() % 2 != 0) throw std::invalid_argument("the _msearch body ends with a header and no search: each header is followed by its search");
  go_on(run);
}

void Api::go_on(const std::shared_ptr<Msearch>& run) {
  const auto blank = [](std::string_view line) { return line.find_first_not_of(" \t\r") == std::string_view::npos; };
  const Respond take = [this, run](ApiReply reply) {
    reply.body->as_object()["status"] = code(reply.status);
    run->responses.push_back(std::move(*reply.body));
    if (!run->going) go_on(run);
  };
  run->going = true;
  while (run->at < run->lines.size() && !run->over) {
    const auto head = run->lines[run->at], body = run->lines[run->at + 1];
    run->at += 2;
    try {
      auto target = run->target;
      if (!blank(head)) {
        const auto header = parse_body(head);
        for (const auto& [key, value] : object_of(header, "_msearch header")) {
          if (key == "index") {
            target.names = strings_of(value, key);
          } else if (key == "ignore_unavailable") {
            target.ignore_unavailable = header_flag(value, key);
          } else if (key == "allow_no_indices") {
            target.allow_no_indices = header_flag(value, key);
          } else if (key == "expand_wildcards") {
            target.expand = expands(strings_of(value, key));
          } else if (key != "preference" && key != "request_cache" && key != "search_type" && key != "ccs_minimize_roundtrips") {
            throw std::invalid_argument("[" + std::string(key) + "] in an _msearch header is not supported by fintand yet");
          }
        }
      }
      search(run->access, target, blank(body) ? json::value() : parse_body(body), run->options, take, run);
    } catch (const std::exception&) {
      take(failure_reply(classify()));
    }
    if (run->responses.size() < run->at / 2) {
      run->going = false;  // `take` goes on once it is answered
      return;
    }
  }
  let_go(_searches_held, run->held);
  if (run->over) {
    run->respond(failure_reply({Status::too_many_requests, "circuit_breaking_exception",
                                "[in_flight_requests] Data too large: the _msearch's answer would pass a bound of search_answer_bytes_caller, "
                                "search_answer_bytes_index or search_answer_bytes_node"}));
    return;
  }
  run->respond(answer(Status::ok, json::object{{"took", took(run->start)}, {"responses", std::move(run->responses)}}));
}

std::int64_t Api::took(dannan::contract::TimePoint start) const { return std::chrono::duration_cast<std::chrono::milliseconds>(_time.now() - start).count(); }

json::object Api::mapping_json(const std::string& name) {
  auto out = to_json(_mappings.get(name).value_or(Mapping{}));
  if (!out.contains("properties")) out["properties"] = json::object{};
  return out;
}

void Api::admit(const Access& access, const std::string& index, const json::value& source, std::optional<Mapping>& known) {
  if (!_indexes.schema(index)) {
    require(access, Privilege::manage, index);
    create_index(index, Mapping{}, _options.shards);
    known.reset();
  }
  if (!known) known = _mappings.get(index).value_or(Mapping{});
  const auto decoded = decode_source(source, *known);
  if (decoded.added.empty()) return;
  const auto merged = merge(*known, Mapping{.dynamic = std::nullopt, .fields = decoded.added});
  _documents.claim(index);
  const auto evolved = _indexes.evolve(index, fields_of(merged));
  if (!evolved) throw index_missing(index);
  _mappings.put(index, evolved->version(), merged);
  known = merged;
}

Api::Outcome Api::update(const Access& access, const std::string& index, const std::string& id, const json::value& body, const Expect& expect) {
  auto [source, condition, answer] = updated(index, id, body, expect);
  if (answer) return std::move(*answer);
  std::optional<Mapping> mapping;
  admit(access, index, source, mapping);
  return wrote(index, id, _documents.put(index, id, text_of(source), condition));
}

Api::Updated Api::updated(const std::string& index, const std::string& id, const json::value& body, const Expect& expect) {
  const json::value* doc = nullptr;
  const json::value* upsert = nullptr;
  auto doc_as_upsert = false, detect_noop = true;
  for (const auto& [key, value] : object_of(body, "[UpdateRequest]")) {
    if (key == "doc")
      doc = &value;
    else if (key == "upsert")
      upsert = &value;
    else if (key == "doc_as_upsert")
      doc_as_upsert = flag_of(value, key);
    else if (key == "detect_noop")
      detect_noop = flag_of(value, key);
    else if (key == "script" || key == "scripted_upsert")
      throw std::invalid_argument("fintand runs no scripts: give the partial document as doc");
    else
      throw Refusal(Status::bad_request, "x_content_parse_exception", "[UpdateRequest] unknown field [" + std::string(key) + "]");
  }
  if (doc == nullptr) throw Refusal(Status::bad_request, "action_request_validation_exception", "Validation Failed: 1: script or doc is missing;");
  object_of(*doc, "[UpdateRequest] doc");
  if (upsert != nullptr) object_of(*upsert, "[UpdateRequest] upsert");

  std::optional<Stored> current;
  if (_indexes.schema(index))
    current = _documents.get(index, id);
  else if (!doc_as_upsert && upsert == nullptr)
    throw index_missing(index);
  if (!current) {
    if (!doc_as_upsert && upsert == nullptr) throw Refusal(Status::not_found, "document_missing_exception", "[" + id + "]: document missing");
    const auto& source = doc_as_upsert ? *doc : *upsert;
    auto create = expect;
    create.create = true;
    return Updated{source, create, std::nullopt};
  }
  if (expect.if_seq_no && (*expect.if_seq_no != current->seq_no || *expect.if_primary_term != current->primary_term))
    throw VersionConflict("[" + id + "]: version conflict, required seqNo [" + std::to_string(*expect.if_seq_no) + "], primary term [" +
                          std::to_string(*expect.if_primary_term) + "]. current document has seqNo [" + std::to_string(current->seq_no) +
                          "] and primary term [" + std::to_string(current->primary_term) + "]");
  const auto standing = json::parse(current->source, nullptr);
  if (!standing || !standing->is_object()) throw std::runtime_error("the document [" + index + "]/[" + id + "] holds a source that is not a JSON object");
  json::value merged = *standing;
  merge_into(merged.as_object(), doc->as_object());
  if (detect_noop && merged == *standing) {
    auto answer = Outcome{.status = Status::ok,
                          .body = json::object{{"_index", index},
                                               {"_id", id},
                                               {"_version", num(current->version)},
                                               {"result", "noop"},
                                               {"_shards", shards_json(0)},
                                               {"_seq_no", num(current->seq_no)},
                                               {"_primary_term", num(current->primary_term)}},
                          .seq = std::nullopt};
    return Updated{{}, {}, std::move(answer)};
  }
  // Over the document it was made from, and no other.
  return Updated{std::move(merged), Expect{.if_seq_no = current->seq_no, .if_primary_term = current->primary_term, .create = expect.create}, std::nullopt};
}

Api::Outcome Api::wrote(const std::string& index, const std::string& id, const Written& written) {
  std::optional<std::uint64_t> seq;
  if (written.result != Result::not_found) {
    seq = written.seq_no;
    auto& last = _last[index];
    last = std::max(last, written.seq_no);
  }
  return Outcome{.status = status_of(written.result), .body = write_json(index, id, written), .seq = seq};
}

void Api::finish(ApiReply reply, Refresh refresh, Writes writes, const Respond& respond) {
  auto ready = refresh == Refresh::none || writes.empty();
  if (!ready) {
    try {
      ready = landed(writes);
    } catch (const std::exception&) {
    }
  }
  if (ready) {
    respond(std::move(reply));
    return;
  }
  _waits.push_back(Wait{std::move(writes), std::move(reply), respond, std::nullopt});
}

bool Api::landed(const Writes& writes) {
  for (const auto& [index, seq] : writes) {
    const auto committed = _indexes.committed(index);
    if (!committed) continue;
    for (const auto& cursor : *committed) {
      const auto at = digits(cursor);
      if (!at || *at < seq) return false;
    }
  }
  return true;
}

}  // namespace fintan::server
