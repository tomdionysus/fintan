//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/index/source.h"
#include "fintan/schema/document.h"
#include "fintan/store/store.h"

namespace fintan::test {

// The host's changes per index, in order; a cursor is the count of changes given before it, in decimal.
class FakeSource final : public index::DocumentSource {
 public:
  index::Changes changes_since(std::string_view index, std::string_view cursor, std::size_t limit) override {
    if (refusals > 0) {
      --refusals;
      throw store::Unavailable("fake source: refused");
    }
    asked.emplace_back(std::string(index), std::string(cursor));
    const auto& all = changes[std::string(index)];
    const std::size_t from = cursor.empty() ? 0 : std::stoul(std::string(cursor));
    index::Changes out;
    for (std::size_t i = from; i < all.size() && out.changes.size() < limit; ++i) out.changes.push_back(all[i]);
    out.next = std::to_string(from + out.changes.size());
    return out;
  }

  void put(const std::string& name, const std::string& id, std::uint64_t version = 1, const std::string& field = "body") {
    changes[name].push_back(index::Change{id, version, schema::Document{id, version, {{field, std::string("red fox")}}}});
  }
  void remove(const std::string& name, const std::string& id, std::uint64_t version) { changes[name].push_back(index::Change{id, version, std::nullopt}); }

  std::map<std::string, std::vector<index::Change>> changes;
  std::vector<std::pair<std::string, std::string>> asked;  // index and cursor
  std::size_t refusals = 0;                                // the next calls throw Unavailable
};

}  // namespace fintan::test
