//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "plugins/auth_lugh/token_groups.h"

#include <algorithm>
#include <boost/json.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include "dannan/identity/secure_memory.h"
#include "lugh/client/api_client.h"

namespace fintan::auth_lugh {

namespace {

// Lugh's user IDs need no escape in a path. Anything else is not one, and must not choose another path.
bool is_user_id(std::string_view subject) {
  return !subject.empty() && std::all_of(subject.begin(), subject.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
  });
}

std::optional<std::vector<std::string>> names_in(const boost::json::value& body) {
  const auto* object = body.if_object();
  const auto* list = object != nullptr ? object->if_contains("groups") : nullptr;
  const auto* groups = list != nullptr ? list->if_array() : nullptr;
  if (groups == nullptr) return std::nullopt;
  std::vector<std::string> out;
  for (const auto& one : *groups) {
    const auto* group = one.if_object();
    const auto* name = group != nullptr ? group->if_contains("name") : nullptr;
    if (name == nullptr || !name->is_string()) return std::nullopt;
    out.emplace_back(name->get_string());
  }
  return out;
}

}  // namespace

TokenGroups::TokenGroups(lugh::client::Https& https, lugh::Executor executor, const dannan::contract::TimeSource& time, const dannan::contract::WallClock& wall,
                         std::map<std::string, OwnToken> own, std::function<void(const std::string&)> warn)
    : _https(https), _executor(std::move(executor)), _time(time), _wall(wall), _own(std::move(own)), _warn(std::move(warn)) {}

void TokenGroups::finish(const Key& key, std::variant<std::vector<std::string>, None> found) {
  auto* groups = std::get_if<std::vector<std::string>>(&found);
  if (groups == nullptr) _warn("the groups of " + key.second + " at " + key.first + " cannot be read: " + std::get<None>(found).why);
  const auto now = _time.now();
  if (_kept.size() >= kMostKept) std::erase_if(_kept, [&](const auto& one) { return one.second.until <= now; });
  if (_kept.size() >= kMostKept) _kept.clear();
  const auto answer = groups != nullptr ? std::move(*groups) : std::vector<std::string>();
  _kept.insert_or_assign(key, Kept{answer, now + (groups != nullptr ? kKept : kFailureKept)});
  const auto told = std::move(_waiting.extract(key).mapped());
  for (const auto& one : told) one(answer);
}

void TokenGroups::find(const std::string& issuer, const std::string& subject, std::chrono::milliseconds deadline, Done done) {
  const Key key{issuer, subject};
  if (const auto kept = _kept.find(key); kept != _kept.end()) {
    if (_time.now() < kept->second.until) {
      const auto groups = kept->second.groups;
      return done(groups);
    }
    _kept.erase(kept);
  }
  auto& waiting = _waiting[key];
  waiting.push_back(std::move(done));
  if (waiting.size() > 1) return;

  if (!is_user_id(subject)) return finish(key, None{"that is not a user ID"});
  const auto own = _own.find(issuer);
  if (own == _own.end()) return finish(key, None{"the plugin has no client there"});
  const auto token = own->second();
  if (const auto* none = std::get_if<None>(&token)) return finish(key, *none);
  const auto& text = std::get<std::string>(token);
  const auto secret = std::make_shared<const dannan::identity::Secret>(std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
  lugh::client::ApiClient api(issuer, secret, _https, _wall);
  api.call({.method = "GET", .path = "/users/" + subject + "/groups", .body = {}, .if_match = {}}, deadline, _executor,
           [this, key](const lugh::Outcome<lugh::client::ApiAnswer>& answered) {
             if (!answered.ok()) return finish(key, None{answered.message});
             auto names = names_in(answered.value.body);
             if (!names) return finish(key, None{"the answer is not a list of groups"});
             finish(key, std::move(*names));
           });
}

}  // namespace fintan::auth_lugh
