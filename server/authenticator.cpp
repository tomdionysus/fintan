//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/authenticator.h"

#include <algorithm>
#include <cstddef>

#include "dannan/encoding/base.h"

namespace fintan::server {

namespace {

bool same_scheme(std::string_view given, std::string_view lower) {
  return std::equal(given.begin(), given.end(), lower.begin(), lower.end(),
                    [](char a, char b) { return (a >= 'A' && a <= 'Z' ? static_cast<char>(a - 'A' + 'a') : a) == b; });
}

}  // namespace

std::optional<Credentials> credentials_of(std::string_view authorization) {
  const auto space = authorization.find(' ');
  if (space == std::string_view::npos) return std::nullopt;
  const auto scheme = authorization.substr(0, space);
  auto value = authorization.substr(space);
  value.remove_prefix(std::min(value.find_first_not_of(' '), value.size()));
  if (value.empty() || value.find_first_of(" \t") != std::string_view::npos) return std::nullopt;
  if (same_scheme(scheme, "bearer")) return Credentials{.kind = Credentials::Kind::bearer, .user = {}, .secret = std::string(value)};
  if (!same_scheme(scheme, "basic")) return std::nullopt;
  const auto bytes = dannan::encoding::base64_decode(value);
  if (!bytes) return std::nullopt;
  const std::string text(bytes->begin(), bytes->end());
  const auto colon = text.find(':');
  if (colon == std::string::npos || colon == 0 || colon + 1 == text.size() || text.find('\0') != std::string::npos) return std::nullopt;
  return Credentials{.kind = Credentials::Kind::basic, .user = text.substr(0, colon), .secret = text.substr(colon + 1)};
}

}  // namespace fintan::server
