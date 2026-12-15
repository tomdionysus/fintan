//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "dannan/contract/time_source.h"
#include "plugins/auth_lugh/directory.h"

namespace fintan::auth_lugh {

// Whom a user and password name (design 9.3). A plain name is a person's, and service/NAME a service's. A success is kept
// a while, and callers asking the same at once share one sign-in. Used on one thread.
class BasicCheck {
 public:
  using Done = std::function<void(Answer)>;
  // A password changed or a user disabled may work this much longer.
  static constexpr std::chrono::milliseconds kKept{30000};
  static constexpr std::size_t kMostKept = 1024;

  // `base_dn` is the top of Lugh's tree. `key` is random, made at start: what is kept is found by an HMAC under it, so no
  // password is. The references outlive this.
  BasicCheck(Directory& directory, const dannan::contract::TimeSource& time, std::string base_dn, std::vector<std::uint8_t> key);

  void check(std::string_view name, std::string_view password, std::chrono::milliseconds deadline, Done done);

 private:
  using Key = std::array<std::uint8_t, 32>;
  struct Kept {
    Answer answer;
    dannan::contract::TimePoint until;
  };

  Key key_of(std::string_view name, std::string_view password) const;
  void keep(const Key& key, const Answer& answer);

  Directory& _directory;
  const dannan::contract::TimeSource& _time;
  const std::string _base_dn;
  const std::vector<std::uint8_t> _key;
  std::map<Key, Kept> _kept;
  // Who waits for each sign-in under way.
  std::map<Key, std::vector<Done>> _waiting;
};

}  // namespace fintan::auth_lugh
