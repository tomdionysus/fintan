//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/roles.h"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <set>
#include <stdexcept>

#include "fintan/index/indexes.h"
#include "server/mapping.h"

namespace fintan::server {

namespace json = dannan::json;

namespace {

constexpr std::string_view kPrefix = "_security/role/";
constexpr std::string_view kDeleted = "deleted";  // the value of a deleted role, which no role's JSON is
constexpr std::size_t kMaxName = 256;
constexpr Privilege kPrivileges[] = {Privilege::read, Privilege::write, Privilege::manage};

EsError bad(const std::string& reason) { return EsError("parse_exception", "failed to parse role: " + reason); }

std::string key_of(std::string_view name) {
  const auto plain = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == '@' || c == ':';
  };
  if (name.empty() || name.size() > kMaxName || !std::all_of(name.begin(), name.end(), plain))
    throw EsError("action_request_validation_exception",
                  "Validation Failed: 1: a role's name is 1 to " + std::to_string(kMaxName) + " letters, digits and the characters _ - . @ and :;");
  return std::string(kPrefix) + std::string(name);
}

// A string or a list of them, none empty.
std::vector<std::string> strings(const json::value& value, std::string_view what) {
  std::vector<std::string> out;
  const auto add = [&](const json::value& item) {
    if (!item.is_string() || item.as_string().empty()) throw bad("[" + std::string(what) + "] holds strings, none empty");
    out.emplace_back(item.as_string());
  };
  if (value.is_array())
    for (const auto& item : value.as_array()) add(item);
  else
    add(value);
  return out;
}

bool is_empty(const json::value& value) {
  return value.is_null() || (value.is_array() && value.as_array().empty()) || (value.is_object() && value.as_object().empty());
}

// A pattern that could match an index: an index's name with '*' for any part of it.
void check_pattern(const std::string& pattern) {
  auto name = pattern;
  std::replace(name.begin(), name.end(), '*', 'a');
  try {
    index::check_index_name(name);
  } catch (const std::invalid_argument&) {
    throw bad("the index pattern [" + pattern + "] matches no index: it is an index's name, '*' standing for any run of characters");
  }
}

json::object index_entry(const json::value& value) {
  if (!value.is_object()) throw bad("[indices] holds objects");
  json::array names, privileges;
  std::set<Privilege> given;
  for (const auto& [key, part] : value.as_object()) {
    if (key == "names") {
      for (const auto& pattern : strings(part, "names")) {
        check_pattern(pattern);
        names.emplace_back(pattern);
      }
    } else if (key == "privileges") {
      for (const auto& name : strings(part, "privileges")) {
        const auto all = name == "all";
        auto known = all;
        for (const auto privilege : kPrivileges) {
          if (!all && name != privilege_name(privilege)) continue;
          given.insert(privilege);
          known = true;
        }
        if (!known) throw bad("unknown index privilege [" + name + "]: fintand has read, write, manage and all");
      }
    } else if (key == "allow_restricted_indices") {
      if (!part.is_bool() || part.as_bool()) throw bad("[allow_restricted_indices] can only be false: fintand has no restricted indices");
    } else if (key == "query" || key == "field_security") {
      if (!is_empty(part)) throw bad("[" + std::string(key) + "] is not supported by fintand: a grant is of whole documents");
    } else {
      throw bad("unexpected field [" + std::string(key) + "] in [indices]");
    }
  }
  if (names.empty() || given.empty()) throw bad("each of [indices] has [names] and [privileges]");
  if (given.size() == std::size(kPrivileges))
    privileges.emplace_back("all");
  else
    for (const auto privilege : given) privileges.emplace_back(privilege_name(privilege));
  return json::object{{"names", std::move(names)}, {"privileges", std::move(privileges)}, {"allow_restricted_indices", false}};
}

json::object metadata_of(const json::value& value) {
  if (!value.is_object()) throw bad("[metadata] is an object");
  for (const auto& [key, part] : value.as_object()) {
    if (key.starts_with("_")) throw bad("metadata keys may not start with [_]");
    if (key == "scopes" || key == "groups") strings(part, "metadata." + std::string(key));
  }
  return value.as_object();
}

// A register's role; none for a deleted one.
std::optional<json::object> decode(std::string_view bytes) {
  if (bytes == kDeleted) return std::nullopt;
  const auto parsed = json::parse(bytes);
  if (!parsed) throw std::runtime_error("a kept role is not JSON");
  return role_body(*parsed);
}

}  // namespace

json::object role_body(const json::value& body) {
  if (!body.is_object()) throw bad("the body is an object");
  json::array indices;
  json::object metadata;
  std::optional<std::string> description;
  for (const auto& [key, value] : body.as_object()) {
    if (key == "indices") {
      if (!value.is_array()) throw bad("[indices] is a list");
      for (const auto& entry : value.as_array()) indices.emplace_back(index_entry(entry));
    } else if (key == "metadata") {
      metadata = metadata_of(value);
    } else if (key == "description") {
      if (!value.is_string()) throw bad("[description] is a string");
      description = std::string(value.as_string());
    } else if (key == "cluster" || key == "applications" || key == "run_as" || key == "global" || key == "remote_indices" || key == "remote_cluster") {
      if (!is_empty(value)) throw bad("[" + std::string(key) + "] is not supported by fintand: a role grants privileges on indices");
    } else if (key == "transient_metadata") {
      // As GET answers it, so that its answer can be put back.
      if (!is_empty(value) && value != json::value(json::object{{"enabled", true}})) throw bad("[transient_metadata] can only be {\"enabled\": true}");
    } else {
      throw bad("unexpected field [" + std::string(key) + "]");
    }
  }
  json::object out{{"cluster", json::array()}, {"indices", std::move(indices)},   {"applications", json::array()},
                   {"run_as", json::array()},  {"metadata", std::move(metadata)}, {"transient_metadata", json::object{{"enabled", true}}}};
  if (description) out["description"] = *description;
  return out;
}

Role role_of(const json::object& body) {
  Role role;
  const auto& metadata = body.at("metadata").as_object();
  const auto holders = [&](std::string_view key, std::set<std::string>& into) {
    const auto* names = metadata.if_contains(key);
    if (names == nullptr) return;
    for (auto& name : strings(*names, key)) into.insert(std::move(name));
  };
  holders("scopes", role.holders.scopes);
  holders("groups", role.holders.groups);
  for (const auto& entry : body.at("indices").as_array()) {
    Grant grant;
    grant.indices = strings(entry.at("names"), "names");
    for (const auto& name : strings(entry.at("privileges"), "privileges"))
      for (const auto privilege : kPrivileges)
        if (name == "all" || name == privilege_name(privilege)) grant.privileges.insert(privilege);
    role.grants.push_back(std::move(grant));
  }
  return role;
}

std::optional<json::object> Roles::get(std::string_view name) {
  const auto kept = _documents.read(key_of(name));
  return kept ? decode(*kept) : std::nullopt;
}

std::vector<std::pair<std::string, json::object>> Roles::list() {
  std::vector<std::pair<std::string, json::object>> out;
  for (const auto& [key, bytes] : _documents.list(kPrefix)) {
    try {
      if (auto body = decode(bytes)) out.emplace_back(key.substr(kPrefix.size()), std::move(*body));
    } catch (const std::exception&) {
    }
  }
  return out;
}

bool Roles::put(std::string_view name, const json::value& body) {
  const auto key = key_of(name);
  const auto bytes = json::to_bytes(json::value(role_body(body)));
  const auto standing = _documents.read(key);
  _documents.commit({store::RegisterOp::put(key, std::string(bytes.begin(), bytes.end()), {})});
  return !standing || *standing == kDeleted;
}

bool Roles::remove(std::string_view name) {
  const auto key = key_of(name);
  const auto standing = _documents.read(key);
  if (!standing || *standing == kDeleted) return false;
  _documents.commit({store::RegisterOp::put(key, std::string(kDeleted), {})});
  return true;
}

const std::vector<Role>& Roles::granted() {
  auto registers = _documents.list(kPrefix);
  if (registers == _registers) return _granted;
  std::vector<Role> roles;
  for (const auto& [key, bytes] : registers) {
    try {
      if (const auto body = decode(bytes)) roles.push_back(role_of(*body));
    } catch (const std::exception&) {
      // Roles only ever add permissions, so one that cannot be read is safely left out.
    }
  }
  _granted = std::move(roles);
  _registers = std::move(registers);
  return _granted;
}

}  // namespace fintan::server
