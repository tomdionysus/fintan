//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <gtest/gtest.h>

#include <atomic>
#include <string>
#include <utility>
#include <vector>

#include "fintan/store/store.h"

// What every implementation of the store's ports does, as one node sees it (fintan/store/store.h): checked against the
// fake (store_fake_test.cpp) and Dagda's adapter. A notice may come on another thread, so `settle` is the caller's
// wait for it: the fake's is nothing, an adapter's a bounded wait.

namespace fintan::test {

inline void check_objects(store::Objects& objects) {
  const auto a = objects.put("segment bytes");
  const auto b = objects.put(std::string("other\0bytes", 11));
  EXPECT_FALSE(a.empty());
  EXPECT_LE(a.size(), index::kMaxIdBytes);
  EXPECT_NE(a, b);
  EXPECT_EQ(objects.put("segment bytes"), a);
  EXPECT_EQ(objects.get(a), "segment bytes");
  EXPECT_EQ(objects.get(b), std::string("other\0bytes", 11));
  EXPECT_EQ(objects.get(objects.put("")), "");
  EXPECT_GE(objects.max_bytes(), 1u << 20);

  // Many together, more than any adapter has under way at once, some of them the same.
  std::vector<std::string> many;
  for (int i = 0; i < 100; ++i) many.push_back("object " + std::to_string(i % 90));
  const auto puts = objects.put_many({many.begin(), many.end()});
  ASSERT_EQ(puts.size(), many.size());
  for (std::size_t at = 0; at < many.size(); ++at) {
    ASSERT_FALSE(puts[at].failed) << at;
    EXPECT_EQ(objects.get(puts[at].id), many[at]);
  }
  EXPECT_EQ(puts[95].id, puts[5].id);
  EXPECT_TRUE(objects.put_many({}).empty());
}

template <class Settle>
void check_registers(store::Registers& registers, const std::string& prefix, Settle settle) {
  std::atomic<int> notices = 0;
  const auto token = registers.watch([&notices] { ++notices; });
  registers.commit({store::RegisterOp::put(prefix + "a/1", "one", {}), store::RegisterOp::put(prefix + "a/2", "two", {}),
                    store::RegisterOp::put(prefix + "b/1", "other", {})});
  settle([&notices] { return notices.load() > 0; });
  EXPECT_GT(notices.load(), 0);
  EXPECT_EQ(registers.read(prefix + "a/1"), "one");
  EXPECT_EQ(registers.read(prefix + "a/3"), std::nullopt);
  EXPECT_EQ(registers.list(prefix + "a/"), (std::vector<std::pair<std::string, std::string>>{{prefix + "a/1", "one"}, {prefix + "a/2", "two"}}));

  registers.commit({store::RegisterOp::remove(prefix + "a/1"), store::RegisterOp::put(prefix + "a/2", "two again", {})});
  EXPECT_EQ(registers.read(prefix + "a/1"), std::nullopt);
  EXPECT_EQ(registers.list(prefix + "a/"), (std::vector<std::pair<std::string, std::string>>{{prefix + "a/2", "two again"}}));

  registers.unwatch(token);
  const int before = notices;
  registers.commit({store::RegisterOp::put(prefix + "c", "unwatched", {})});
  EXPECT_EQ(notices.load(), before);
}

inline void check_leases(store::Leases& leases, const std::string& name) {
  const auto mine = leases.acquire(name).mine;
  ASSERT_TRUE(mine);
  EXPECT_FALSE(mine->holder.empty());
  EXPECT_GE(mine->epoch, 1u);
  EXPECT_EQ(leases.acquire(name).mine, mine);  // held here: the same lease
  EXPECT_TRUE(leases.stands(name, *mine));

  auto other = *mine;
  other.epoch += 1;
  EXPECT_FALSE(leases.stands(name, other));

  leases.release(name, *mine);
  EXPECT_FALSE(leases.stands(name, *mine));
  const auto again = leases.acquire(name).mine;
  ASSERT_TRUE(again);
  EXPECT_TRUE(index::stands_over(*again, *mine));
  leases.release(name, *mine);  // no longer stands: nothing
  EXPECT_TRUE(leases.stands(name, *again));
}

}  // namespace fintan::test
