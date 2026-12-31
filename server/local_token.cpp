//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/local_token.h"

#include <exception>
#include <sstream>

#include "dannan/config/config.h"
#include "dannan/encoding/base.h"

namespace fintan::server {

namespace {

using dannan::config::ConfigError;

bool is_token_character(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; }

std::string octal(unsigned mode) {
  std::ostringstream out;
  out << '0' << std::oct << mode;
  return out.str();
}

}  // namespace

std::string local_token(TokenFile& file, const std::function<std::vector<std::uint8_t>(std::size_t)>& random) {
  const auto where = "the local token file " + file.where();
  TokenFileState state;
  try {
    state = file.read();
  } catch (const std::exception& failure) {
    throw ConfigError(where + " cannot be read: " + failure.what());
  }
  if (!state.exists) {
    const auto drawn = random(kTokenBytes);
    if (drawn.size() != kTokenBytes) throw ConfigError("the random source gave too few bytes for " + where);
    auto token = dannan::encoding::base64url(drawn);
    try {
      file.create(token);
    } catch (const std::exception& failure) {
      throw ConfigError(where + " cannot be made: " + failure.what());
    }
    return token;
  }
  if (!state.regular) throw ConfigError(where + " is not a regular file (a link is not followed)");
  if (!state.owned) throw ConfigError(where + " is not owned by the node's user, so another user could have set it");
  if ((state.mode & ~0600u) != 0)
    throw ConfigError(where + " has mode " + octal(state.mode) + ", wider than 0600, so another user could read it: make it 0600");
  auto text = std::move(state.text);
  if (!text.empty() && text.back() == '\n') text.pop_back();
  bool one = text.size() == kTokenLength;
  for (const char c : text) one = one && is_token_character(c);
  if (!one)
    throw ConfigError(where + " does not hold one token (" + std::to_string(kTokenLength) +
                      " base64url characters): remove it, and the next start makes another");
  return text;
}

bool is_loopback(const boost::asio::ip::address& address) {
  if (address.is_v6() && address.to_v6().is_v4_mapped()) return boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, address.to_v6()).is_loopback();
  return address.is_loopback();
}

}  // namespace fintan::server
