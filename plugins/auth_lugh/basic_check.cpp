//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "plugins/auth_lugh/basic_check.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "dannan/identity/crypto.h"
#include "plugins/auth_lugh/ldap.h"

namespace fintan::auth_lugh {

namespace {

constexpr std::string_view kService = "service/";

Answer refused(std::string why) { return {.verdict = Answer::Verdict::refused, .subject = {}, .scopes = {}, .groups = {}, .why = std::move(why)}; }

}  // namespace

BasicCheck::BasicCheck(Directory& directory, const dannan::contract::TimeSource& time, std::string base_dn, std::vector<std::uint8_t> key)
    : _directory(directory), _time(time), _base_dn(std::move(base_dn)), _key(std::move(key)) {}

BasicCheck::Key BasicCheck::key_of(std::string_view name, std::string_view password) const {
  std::vector<std::uint8_t> data(name.begin(), name.end());
  // Neither holds a NUL (check()), so no two pairs make one text.
  data.push_back(0);
  std::transform(password.begin(), password.end(), std::back_inserter(data), [](char c) { return static_cast<std::uint8_t>(c); });
  return dannan::identity::hmac_sha256(_key, data);
}

void BasicCheck::keep(const Key& key, const Answer& answer) {
  const auto now = _time.now();
  if (_kept.size() >= kMostKept) std::erase_if(_kept, [&](const auto& one) { return one.second.until <= now; });
  if (_kept.size() >= kMostKept) _kept.clear();
  _kept.insert_or_assign(key, Kept{answer, now + kKept});
}

void BasicCheck::check(std::string_view name, std::string_view password, std::chrono::milliseconds deadline, Done done) {
  const bool service = name.starts_with(kService);
  const auto uid = service ? name.substr(kService.size()) : name;
  if (uid.empty()) return done(refused("no user name"));
  // A bind with a name and no password proves nothing, whatever it answers (RFC 4513 section 5.1.2).
  if (password.empty()) return done(refused("no password"));
  if (name.find('\0') != std::string_view::npos || password.find('\0') != std::string_view::npos) return done(refused("a NUL in the user name or password"));

  const auto key = key_of(name, password);
  if (const auto kept = _kept.find(key); kept != _kept.end()) {
    if (_time.now() < kept->second.until) {
      const auto answer = kept->second.answer;
      return done(answer);
    }
    _kept.erase(kept);
  }
  auto& waiting = _waiting[key];
  waiting.push_back(std::move(done));
  if (waiting.size() > 1) return;
  _directory.sign_in("uid=" + ldap::escaped(uid) + (service ? ",ou=services," : ",ou=people,") + _base_dn, std::string(password), deadline,
                     [this, key](const Answer& answer) {
                       if (answer.verdict == Answer::Verdict::accepted) keep(key, answer);
                       const auto told = std::move(_waiting.extract(key).mapped());
                       for (const auto& one : told) one(answer);
                     });
}

}  // namespace fintan::auth_lugh
