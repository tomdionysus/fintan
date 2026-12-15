//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "plugins/auth_lugh/token_check.h"

#include <algorithm>
#include <boost/json.hpp>
#include <cstdint>
#include <optional>
#include <utility>
#include <variant>

namespace fintan::auth_lugh {

namespace {

using State = lugh::client::HttpsKeySource::State;

std::optional<std::string> base64url_text(std::string_view text) {
  std::string out;
  std::uint32_t bits = 0;
  int held = 0;
  for (const char c : text) {
    std::uint32_t value = 0;
    if (c >= 'A' && c <= 'Z') {
      value = static_cast<std::uint32_t>(c - 'A');
    } else if (c >= 'a' && c <= 'z') {
      value = static_cast<std::uint32_t>(c - 'a') + 26;
    } else if (c >= '0' && c <= '9') {
      value = static_cast<std::uint32_t>(c - '0') + 52;
    } else if (c == '-') {
      value = 62;
    } else if (c == '_') {
      value = 63;
    } else {
      return std::nullopt;
    }
    bits = ((bits << 6) | value) & 0xffffu;
    held += 6;
    if (held >= 8) {
      held -= 8;
      out.push_back(static_cast<char>(static_cast<unsigned char>((bits >> held) & 0xffu)));
    }
  }
  return out;
}

// The issuer a token says it is from, unproven: only for telling "not yet" from "no" once it has failed.
std::optional<std::string> claimed_issuer(std::string_view token) {
  const auto first = token.find('.');
  if (first == std::string_view::npos) return std::nullopt;
  const auto second = token.find('.', first + 1);
  if (second == std::string_view::npos) return std::nullopt;
  const auto text = base64url_text(token.substr(first + 1, second - first - 1));
  if (!text) return std::nullopt;
  boost::system::error_code failed;
  const auto claims = boost::json::parse(*text, failed);
  if (failed || !claims.is_object()) return std::nullopt;
  const auto* issuer = claims.as_object().if_contains("iss");
  if (issuer == nullptr || !issuer->is_string()) return std::nullopt;
  return std::string(issuer->as_string());
}

}  // namespace

CheckedToken check_token(const lugh::client::RelyingParty& tokens, std::string_view token) {
  CheckedToken checked_token;
  auto& out = checked_token.answer;
  auto checked = tokens.verify(token);
  if (auto* why = std::get_if<std::string>(&checked)) {
    out.verdict = Answer::Verdict::refused;
    out.why = std::move(*why);
    const auto issuer = claimed_issuer(token);
    if (!issuer) return checked_token;
    const auto states = tokens.status();
    const auto waiting =
        std::find_if(states.begin(), states.end(), [&](const auto& state) { return state.issuer == *issuer && state.state == State::waiting; });
    if (waiting == states.end()) return checked_token;
    out.verdict = Answer::Verdict::unavailable;
    out.why = "the keys of " + waiting->issuer + " have not come yet";
    if (!waiting->last_error.empty()) out.why += ": " + waiting->last_error;
    return checked_token;
  }
  auto& access = std::get<lugh::client::AccessToken>(checked);
  if (access.jkt || access.x5t) {
    out.verdict = Answer::Verdict::refused;
    out.why = "the token is bound to a key or certificate, whose proof this plugin cannot see";
    return checked_token;
  }
  out.verdict = Answer::Verdict::accepted;
  checked_token.person = access.subject != access.client_id;
  checked_token.issuer = std::move(access.issuer);
  out.subject = std::move(access.subject);
  out.scopes = std::move(access.scopes);
  return checked_token;
}

}  // namespace fintan::auth_lugh
