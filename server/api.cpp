//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/api.h"

#include <algorithm>
#include <charconv>
#include <exception>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "fintan/schema/schema.h"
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

// The query parameters every endpoint takes.
constexpr std::string_view kAnyRequest[] = {"pretty", "human", "error_trace"};

// Refuses a query parameter the endpoint does not take, as Elasticsearch does.
void allow(const ApiRequest& request, std::initializer_list<std::string_view> names) {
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
  const auto source = param(request, "_source");
  const auto includes = param(request, "_source_includes");
  const auto excludes = param(request, "_source_excludes");
  if (includes || excludes) {
    json::object filter;
    if (includes)
      filter["includes"] = list_of(*includes);
    else if (source && *source != "true" && *source != "false")
      filter["includes"] = list_of(*source);
    if (excludes) filter["excludes"] = list_of(*excludes);
    with()["_source"] = std::move(filter);
  } else if (source) {
    with()["_source"] = *source == "true" || *source == "false" ? json::value(*source == "true") : json::value(list_of(*source));
  }
  return body;
}

}  // namespace

void Api::handle(const ApiRequest& request, Respond respond) {
  const Respond answer_with = request.method == Verb::head ? Respond([respond](ApiReply reply) {
    reply.body.reset();
    respond(std::move(reply));
  })
                                                           : respond;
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
  for (auto& wait : done) wait.respond(std::move(wait.reply));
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
      json::object settings{{"number_of_shards", std::to_string(status->shards.size())}, {"number_of_replicas", "0"}, {"provided_name", name}};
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
      if (forward(request, index, respond)) return true;
      if (!_indexes.schema(index)) throw index_missing(index);
      refresh(request, {index}, respond);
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
  auto outcome = wrote(index, id, write(request.access, index, id, source, request.body, expect));
  const auto refresh = !mode || *mode == "false" ? Refresh::none : *mode == "wait_for" ? Refresh::wait : Refresh::forced;
  if (refresh == Refresh::forced) outcome.body["forced_refresh"] = true;
  finish(answer(outcome.status, std::move(outcome.body)), refresh, outcome.seq ? Writes{{index, *outcome.seq}} : Writes{}, respond);
}

void Api::get_document(const ApiRequest& request, const Respond& respond, const std::string& id, bool source_only) {
  require(request.access, Privilege::read, request.segments[0]);
  allow(request, {"_source", "realtime", "preference", "refresh"});
  auto with_source = true;
  if (const auto wanted = param(request, "_source")) {
    if (*wanted == "false")
      with_source = false;
    else if (!wanted->empty() && *wanted != "true")
      throw std::invalid_argument("fintand takes _source=true or false, not [" + *wanted + "]");
  }
  const auto& index = request.segments[0];
  if (!_indexes.schema(index)) throw index_missing(index);
  const auto stored = _documents.get(index, id);
  const auto source = [&] {
    auto parsed = json::parse(stored->source, nullptr);
    if (!parsed) throw std::runtime_error("the document [" + index + "]/[" + id + "] holds a source that is not JSON");
    return std::move(*parsed);
  };
  if (source_only) {
    if (!stored) throw Refusal(Status::not_found, "resource_not_found_exception", "Document not found [" + index + "]/[" + id + "]");
    respond(answer(Status::ok, source()));
    return;
  }
  if (!stored) {
    respond(answer(Status::not_found, json::object{{"_index", index}, {"_id", id}, {"found", false}}));
    return;
  }
  json::object body{
      {"_index", index}, {"_id", id}, {"_version", num(stored->version)}, {"_seq_no", num(stored->seq_no)}, {"_primary_term", num(stored->primary_term)},
      {"found", true}};
  if (with_source) body["_source"] = source();
  respond(answer(Status::ok, std::move(body)));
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

bool Api::forward(const ApiRequest& request, const std::string& index, const Respond& respond) {
  const auto node = owner_of(request, index);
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
    respond(answer(Status::ok, json::object{{"took", 0}, {"errors", errors}, {"items", std::move(items)}}));
  }
};

}  // namespace

void Api::bulk(const ApiRequest& request, const std::string& default_index, const Respond& respond) {
  struct Action {
    std::string_view line;
    std::string kind;
    std::string index;
    std::optional<std::string> id;
    Expect expect;
    std::string_view source;
  };
  std::vector<Action> actions;
  std::string_view rest = request.body;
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
    Action action{*text, kind, default_index, std::nullopt, Expect{}, {}};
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
  std::vector<std::size_t> here;
  for (std::size_t at = 0; at < actions.size(); ++at) {
    const auto& index = actions[at].index;
    auto found = owners.find(index);
    if (found == owners.end()) found = owners.emplace(index, request.access.may(Privilege::write, index) ? owner_of(request, index) : std::nullopt).first;
    if (found->second)
      others[*found->second].push_back(at);
    else
      here.push_back(at);
  }

  const auto gathered = std::make_shared<Gathered>();
  for (const auto& action : actions) gathered->actions.push_back({action.kind, action.index, action.id.value_or("")});
  gathered->items.resize(actions.size());
  gathered->left = others.size() + 1;
  gathered->respond = respond;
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

  Writes writes;
  for (const auto at : here) {
    auto& action = actions[at];
    auto& id = gathered->actions[at].id;
    json::object item;
    try {
      if (action.index.empty()) throw Refusal(Status::bad_request, "action_request_validation_exception", "Validation Failed: 1: index is missing;");
      require(request.access, Privilege::write, action.index);
      Outcome outcome;
      if (action.kind == "index" || action.kind == "create") {
        if (!action.id) {
          id = _new_id();
          action.expect.create = true;
        }
        if (action.kind == "create") action.expect.create = true;
        const auto source = parse_body(action.source);
        outcome = wrote(action.index, id, write(request.access, action.index, id, source, action.source, action.expect));
      } else {
        if (!action.id) throw Refusal(Status::bad_request, "action_request_validation_exception", "Validation Failed: 1: id is missing;");
        if (action.kind == "update") {
          outcome = update(request.access, action.index, id, parse_body(action.source), action.expect);
        } else {
          if (!_indexes.schema(action.index)) throw index_missing(action.index);
          outcome = wrote(action.index, id, _documents.remove(action.index, id, action.expect));
        }
      }
      item = std::move(outcome.body);
      item["status"] = code(outcome.status);
      if (outcome.seq) add_write(writes, action.index, *outcome.seq);
      gathered->items[at] = json::object{{action.kind, std::move(item)}};
    } catch (const std::exception&) {
      gathered->fail(at, classify());
    }
  }
  const auto mode = param(request, "refresh");
  finish(ApiReply{}, !mode || *mode == "false" ? Refresh::none : Refresh::wait, std::move(writes), [gathered](ApiReply) { gathered->settle(); });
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
    respond(answer(Status::ok,
                   search(request.access, target, search_body(request), switch_of(request, "typed_keys"), switch_of(request, "rest_total_hits_as_int"))));
    return;
  }
  allow(request, {"q", "df", "default_operator", "lenient", "analyze_wildcard", "ignore_unavailable", "allow_no_indices", "expand_wildcards", "preference"});
  auto body = request.body.empty() ? json::value() : parse_body(request.body);
  if (auto query = q_query(request)) {
    if (body.is_null()) body = json::object{};
    object_of(body, "count");
    body.as_object()["query"] = std::move(*query);
  }
  respond(answer(Status::ok, count(request.access, target, body)));
}

std::vector<std::string> Api::resolve(const Access& access, const Target& target) {
  std::set<std::string> found;
  std::optional<std::vector<std::string>> standing;
  const auto expand = [&](std::string_view pattern) {
    if (!standing) {
      standing = target.expand ? _indexes.list() : std::vector<std::string>();
      std::erase_if(*standing, [&](const std::string& name) { return !access.may(Privilege::read, name); });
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
      require(access, Privilege::read, name);
      const std::string index(name);
      check_name(index);
      if (_indexes.schema(index))
        found.insert(index);
      else if (!target.ignore_unavailable)
        throw index_missing(index);
    }
  }
  if (found.empty() && !target.allow_no_indices) throw index_missing(target.names.empty() ? "_all" : target.names.front());
  return {found.begin(), found.end()};
}

json::object Api::search(const Access& access, const Target& target, const json::value& body, bool typed_keys, bool total_as_int) {
  const auto one = target.one();
  std::vector<SearchedIndex> parts;
  std::size_t shards = 0;
  for (auto& index : resolve(access, target)) {
    const auto status = _indexes.status(index);
    if (!status) throw index_missing(index);
    shards += status->shards.size();
    const auto among = one ? std::nullopt : std::optional<std::string_view>(index);
    auto read = parse_search(body, _mappings.get(index).value_or(Mapping{}), among);
    parts.push_back({.index = std::move(index), .search = std::move(read), .results = {}});
  }
  // No index: the body is read all the same, so that one malformed is refused whatever stands.
  const auto none = parts.empty();
  if (none) parts.push_back({.index = "", .search = parse_search(body, Mapping{}, one ? std::nullopt : std::optional<std::string_view>("")), .results = {}});
  const auto from = parts.front().search.request.from, size = parts.front().search.request.size;
  if (!none)
    for (auto& part : parts) {
      // Any of its first from + size hits may fall in the window.
      part.search.request.from = 0;
      part.search.request.size = from + size;
      auto results = _indexes.search(part.index, part.search.request);
      if (!results) throw index_missing(part.index);
      part.results = std::move(*results);
    }
  return search_reply(
      parts, merge_results(parts, from, size), [&](std::string_view index, std::string_view id) { return _documents.get(index, id); }, _highlighters,
      ReplyOptions{.shards = shards, .index_in_sort = !one, .typed_keys = typed_keys, .total_as_int = total_as_int});
}

json::object Api::count(const Access& access, const Target& target, const json::value& body) {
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
  std::size_t total = 0, shards = 0;
  const auto indexes = resolve(access, target);
  if (indexes.empty()) read(Mapping{});
  for (const auto& index : indexes) {
    const auto status = _indexes.status(index);
    if (!status) throw index_missing(index);
    const auto results = _indexes.search(index, read(_mappings.get(index).value_or(Mapping{})));
    if (!results) throw index_missing(index);
    total += results->total;
    shards += status->shards.size();
  }
  return json::object{{"count", num(total)}, {"_shards", json::object{{"total", num(shards)}, {"successful", num(shards)}, {"skipped", 0}, {"failed", 0}}}};
}

void Api::msearch(const ApiRequest& request, const Target& default_target, const Respond& respond) {
  allow(request, {"typed_keys", "rest_total_hits_as_int", "max_concurrent_searches", "max_concurrent_shard_requests", "search_type", "ccs_minimize_roundtrips",
                  "ignore_unavailable", "allow_no_indices", "expand_wildcards"});
  const auto typed_keys = switch_of(request, "typed_keys");
  const auto total_as_int = switch_of(request, "rest_total_hits_as_int");
  std::vector<std::string_view> lines;
  std::string_view rest = request.body;
  while (!rest.empty()) {
    const auto end = rest.find('\n');
    lines.push_back(rest.substr(0, end));
    rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
  }
  if (lines.empty()) throw Refusal(Status::bad_request, "action_request_validation_exception", "Validation Failed: 1: no requests added;");
  if (lines.size() % 2 != 0) throw std::invalid_argument("the _msearch body ends with a header and no search: each header is followed by its search");
  const auto blank = [](std::string_view line) { return line.find_first_not_of(" \t\r") == std::string_view::npos; };
  json::array responses;
  for (std::size_t at = 0; at < lines.size(); at += 2) {
    try {
      auto target = default_target;
      if (!blank(lines[at])) {
        const auto header = parse_body(lines[at]);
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
      auto reply = search(request.access, target, blank(lines[at + 1]) ? json::value() : parse_body(lines[at + 1]), typed_keys, total_as_int);
      reply["status"] = 200;
      responses.push_back(std::move(reply));
    } catch (const std::exception&) {
      responses.push_back(std::move(*failure_reply(classify()).body));
    }
  }
  respond(answer(Status::ok, json::object{{"took", 0}, {"responses", std::move(responses)}}));
}

json::object Api::mapping_json(const std::string& name) {
  auto out = to_json(_mappings.get(name).value_or(Mapping{}));
  if (!out.contains("properties")) out["properties"] = json::object{};
  return out;
}

Written Api::write(const Access& access, const std::string& index, const std::string& id, const json::value& source, std::string_view text,
                   const Expect& expect) {
  if (!_indexes.schema(index)) {
    require(access, Privilege::manage, index);
    create_index(index, Mapping{}, _options.shards);
  }
  const auto standing = _mappings.get(index).value_or(Mapping{});
  const auto decoded = decode_source(source, standing);
  if (!decoded.added.empty()) {
    const auto merged = merge(standing, Mapping{.dynamic = std::nullopt, .fields = decoded.added});
    _documents.claim(index);
    const auto evolved = _indexes.evolve(index, fields_of(merged));
    if (!evolved) throw index_missing(index);
    _mappings.put(index, evolved->version(), merged);
  }
  return _documents.put(index, id, text, expect);
}

Api::Outcome Api::update(const Access& access, const std::string& index, const std::string& id, const json::value& body, const Expect& expect) {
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
    return wrote(index, id, write(access, index, id, source, text_of(source), create));
  }
  if (expect.if_seq_no && (*expect.if_seq_no != current->seq_no || *expect.if_primary_term != current->primary_term))
    throw VersionConflict("[" + id + "]: version conflict, required seqNo [" + std::to_string(*expect.if_seq_no) + "], primary term [" +
                          std::to_string(*expect.if_primary_term) + "]. current document has seqNo [" + std::to_string(current->seq_no) +
                          "] and primary term [" + std::to_string(current->primary_term) + "]");
  const auto standing = json::parse(current->source, nullptr);
  if (!standing || !standing->is_object()) throw std::runtime_error("the document [" + index + "]/[" + id + "] holds a source that is not a JSON object");
  json::value merged = *standing;
  merge_into(merged.as_object(), doc->as_object());
  if (detect_noop && merged == *standing)
    return Outcome{.status = Status::ok,
                   .body = json::object{{"_index", index},
                                        {"_id", id},
                                        {"_version", num(current->version)},
                                        {"result", "noop"},
                                        {"_shards", shards_json(0)},
                                        {"_seq_no", num(current->seq_no)},
                                        {"_primary_term", num(current->primary_term)}},
                   .seq = std::nullopt};
  return wrote(index, id, write(access, index, id, merged, text_of(merged), expect));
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
