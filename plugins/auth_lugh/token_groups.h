//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <chrono>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "dannan/contract/time_source.h"
#include "lugh/client/https.h"

namespace fintan::auth_lugh {

// The groups of the person a token names, from Lugh's API (design 9.3): a token does not carry them. They are kept a while,
// and callers asking for one person at once share one call. Used on the executor's one thread.
class TokenGroups {
 public:
  using Done = std::function<void(std::vector<std::string>)>;
  // The plugin's own access token at one issuer, or why there is none.
  struct None {
    std::string why;
  };
  using OwnToken = std::function<std::variant<std::string, None>()>;
  // A person taken out of a group may keep it this much longer.
  static constexpr std::chrono::milliseconds kKept{30000};
  // A failure is kept too, so a Lugh that does not answer holds up one request in a while and not every one.
  static constexpr std::chrono::milliseconds kFailureKept{5000};
  static constexpr std::size_t kMostKept = 1024;

  // `own` has each issuer's. `warn` is told of each failure once. The references outlive this.
  TokenGroups(lugh::client::Https& https, lugh::Executor executor, const dannan::contract::TimeSource& time, const dannan::contract::WallClock& wall,
              std::map<std::string, OwnToken> own, std::function<void(const std::string&)> warn);

  // The groups of `subject`, whom a token of `issuer`'s names; none when they cannot be read by the deadline.
  void find(const std::string& issuer, const std::string& subject, std::chrono::milliseconds deadline, Done done);

 private:
  // A subject means something only at its issuer.
  using Key = std::pair<std::string, std::string>;
  struct Kept {
    std::vector<std::string> groups;
    dannan::contract::TimePoint until;
  };

  void finish(const Key& key, std::variant<std::vector<std::string>, None> found);

  lugh::client::Https& _https;
  const lugh::Executor _executor;
  const dannan::contract::TimeSource& _time;
  const dannan::contract::WallClock& _wall;
  const std::map<std::string, OwnToken> _own;
  const std::function<void(const std::string&)> _warn;
  std::map<Key, Kept> _kept;
  // Who waits for each call under way.
  std::map<Key, std::vector<Done>> _waiting;
};

}  // namespace fintan::auth_lugh
