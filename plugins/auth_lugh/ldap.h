//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The little of LDAP version 3 (RFC 4511) a sign-in needs: a simple bind, a read of one entry, and their answers.

namespace fintan::auth_lugh::ldap {

inline constexpr std::uint8_t kBindResponse = 0x61;
inline constexpr std::uint8_t kSearchEntry = 0x64;
inline constexpr std::uint8_t kSearchDone = 0x65;

// Result codes.
inline constexpr std::int64_t kSuccess = 0;
inline constexpr std::int64_t kInappropriateAuthentication = 48;
inline constexpr std::int64_t kInvalidCredentials = 49;

std::string bind_request(std::uint8_t id, std::string_view dn, std::string_view password);
// The entry `dn` itself, with these attributes.
std::string read_request(std::uint8_t id, std::string_view dn, const std::vector<std::string>& attributes);
std::string unbind_request(std::uint8_t id);

struct Message {
  std::int64_t id = 0;
  // The operation's tag.
  std::uint8_t op = 0;
  // A result's; -1 in an entry.
  std::int64_t code = -1;
  // An entry's, each type with its values.
  std::vector<std::pair<std::string, std::vector<std::string>>> attributes;
};

// The largest answer read: an entry in thousands of groups is well within it.
inline constexpr std::size_t kMostMessageBytes = 1u << 20;

struct Taken {
  enum class State { message, more, invalid };
  State state = State::invalid;
  Message message;
};

// The first message of `held`, taken off it; `more` while it is not all there. Invalid: not LDAP, or too large.
Taken take(std::string& held);

// A value as it is written in a DN (RFC 4514 section 2.4).
std::string escaped(std::string_view value);
// The value of the cn a group's DN starts with; none for a DN that does not.
std::optional<std::string> group_name(std::string_view dn);

}  // namespace fintan::auth_lugh::ldap
