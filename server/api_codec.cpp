//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/api_codec.h"

#include <boost/beast/http/status.hpp>
#include <boost/beast/http/verb.hpp>
#include <cstddef>
#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace fintan::server {

namespace {

constexpr std::size_t kLength = 4;
constexpr Privilege kPrivileges[] = {Privilege::read, Privilege::write, Privilege::manage};

json::value text(std::string_view from) { return json::value(from); }

std::string string_of(const json::value& value) { return std::string(value.as_string()); }

json::object access_json(const Access& access) {
  json::array grants;
  for (const auto& grant : access.grants()) {
    json::array indices, privileges;
    for (const auto& pattern : grant.indices) indices.push_back(text(pattern));
    for (const auto privilege : grant.privileges) privileges.push_back(text(privilege_name(privilege)));
    grants.push_back(json::object{{"indices", std::move(indices)}, {"privileges", std::move(privileges)}});
  }
  return json::object{{"subject", text(access.subject())}, {"everything", access.administers()}, {"grants", std::move(grants)}};
}

Privilege privilege_of(std::string_view name) {
  for (const auto privilege : kPrivileges)
    if (name == privilege_name(privilege)) return privilege;
  throw std::invalid_argument("no such privilege");
}

Access access_from(const json::object& from) {
  auto subject = string_of(from.at("subject"));
  if (from.at("everything").as_bool()) return Access::everything(std::move(subject));
  std::vector<Grant> grants;
  for (const auto& item : from.at("grants").as_array()) {
    Grant grant;
    for (const auto& pattern : item.at("indices").as_array()) grant.indices.push_back(string_of(pattern));
    for (const auto& name : item.at("privileges").as_array()) grant.privileges.insert(privilege_of(name.as_string()));
    grants.push_back(std::move(grant));
  }
  return Access(std::move(subject), std::move(grants));
}

}  // namespace

std::vector<std::uint8_t> encode_request(const ApiRequest& request) {
  json::array segments, query;
  for (const auto& segment : request.segments) segments.push_back(text(segment));
  for (const auto& [name, value] : request.query) query.push_back(json::array{text(name), text(value)});
  const auto head = json::to_bytes(json::object{{"method", text(std::string_view(boost::beast::http::to_string(request.method)))},
                                                {"segments", std::move(segments)},
                                                {"query", std::move(query)},
                                                {"access", access_json(request.access)}});
  std::vector<std::uint8_t> out;
  out.reserve(kLength + head.size() + request.body.size());
  for (std::size_t at = 0; at < kLength; ++at) out.push_back(static_cast<std::uint8_t>(head.size() >> (8 * (kLength - 1 - at)) & 0xff));
  out.insert(out.end(), head.begin(), head.end());
  out.insert(out.end(), request.body.begin(), request.body.end());
  return out;
}

std::optional<ApiRequest> decode_request(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < kLength) return std::nullopt;
  std::size_t length = 0;
  for (std::size_t at = 0; at < kLength; ++at) length = length << 8 | bytes[at];
  bytes = bytes.subspan(kLength);
  if (length > bytes.size()) return std::nullopt;
  const auto head = json::parse(bytes.first(length));
  if (!head) return std::nullopt;
  try {
    ApiRequest out;
    const auto& from = head->as_object();
    out.method = boost::beast::http::string_to_verb(string_of(from.at("method")));
    if (out.method == dannan::http::Verb::unknown) return std::nullopt;
    for (const auto& segment : from.at("segments").as_array()) out.segments.push_back(string_of(segment));
    for (const auto& pair : from.at("query").as_array()) out.query.emplace(string_of(pair.as_array().at(0)), string_of(pair.as_array().at(1)));
    out.access = access_from(from.at("access").as_object());
    const auto body = bytes.subspan(length);
    out.body.assign(body.begin(), body.end());
    out.forwarded = true;
    return out;
  } catch (const std::exception&) {  // a key missing, or a value of another kind
    return std::nullopt;
  }
}

std::vector<std::uint8_t> encode_reply(const ApiReply& reply) {
  json::object out{{"status", static_cast<std::int64_t>(static_cast<unsigned>(reply.status))}};
  if (reply.body) out["body"] = *reply.body;
  return json::to_bytes(out);
}

std::optional<ApiReply> decode_reply(std::span<const std::uint8_t> bytes) {
  auto parsed = json::parse(bytes);
  if (!parsed || !parsed->is_object()) return std::nullopt;
  auto& from = parsed->as_object();
  const auto* status = from.if_contains("status");
  if (status == nullptr || !status->is_int64() || status->as_int64() < 100 || status->as_int64() > 599) return std::nullopt;
  ApiReply out{.status = static_cast<dannan::http::Status>(status->as_int64()), .body = std::nullopt};
  if (auto* body = from.if_contains("body")) out.body = std::move(*body);
  return out;
}

}  // namespace fintan::server
