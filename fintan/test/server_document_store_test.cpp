//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <vector>

#include "fintan/test/fake_store.h"
#include "server/document_store.h"

using fintan::index::Change;
using fintan::server::Attempt;
using fintan::server::DocumentStore;
using fintan::server::Edit;
using fintan::server::Expect;
using fintan::server::NotOwner;
using fintan::server::Result;
using fintan::server::VersionConflict;
using fintan::test::FakeCluster;
using fintan::test::FakeNode;

namespace {

const Expect kCreate{.if_seq_no = std::nullopt, .if_primary_term = std::nullopt, .create = true};

// The source's one field is its whole text, so a change shows which source it carries.
fintan::schema::Document decode(std::string_view, std::string_view source) {
  fintan::schema::Document document;
  document.values.emplace_back("body", std::string(source));
  return document;
}

struct Node {
  Node(FakeCluster& cluster, std::string id)
      : fake(cluster, std::move(id)), store(fake, fake, fake, decode, [this](std::string_view index) { changed.emplace_back(index); }) {}

  FakeNode fake;
  std::vector<std::string> changed;
  DocumentStore store;
};

// An attempt as "result@seq v version", or the first words of why it failed.
std::string told(const Attempt& attempt) {
  try {
    if (attempt.failed) std::rethrow_exception(attempt.failed);
  } catch (const VersionConflict&) {
    return "conflict";
  } catch (const fintan::store::Unavailable&) {
    return "unavailable";
  } catch (const std::invalid_argument&) {
    return "invalid";
  }
  static constexpr const char* kResults[] = {"created", "updated", "deleted", "not_found"};
  return std::string(kResults[static_cast<std::size_t>(attempt.written->result)]) + "@" + std::to_string(attempt.written->seq_no) + " v" +
         std::to_string(attempt.written->version);
}

std::vector<std::string> told(const std::vector<Attempt>& attempts) {
  std::vector<std::string> out;
  for (const auto& attempt : attempts) out.push_back(told(attempt));
  return out;
}

std::string body(const Change& change) { return change.document ? std::get<std::string>(change.document->values.at(0).second) : "<removed>"; }

// Every change of the index from the cursor, pulled `limit` at a time, as "id@version:body".
std::vector<std::string> pull(DocumentStore& store, std::string& cursor, std::size_t limit = 100) {
  std::vector<std::string> out;
  for (;;) {
    const auto batch = store.changes_since("mail", cursor, limit);
    for (const auto& change : batch.changes) {
      out.push_back(change.id + "@" + std::to_string(change.version) + ":" + body(change));
      if (change.document) {
        EXPECT_EQ(change.document->id, change.id);
        EXPECT_EQ(change.document->version, change.version);
      }
    }
    EXPECT_LE(batch.changes.size(), limit);
    const bool more = batch.next != cursor && !batch.changes.empty();
    cursor = batch.next;
    if (!more) return out;
  }
}

}  // namespace

TEST(ServerDocumentStore, AWriteIsOrderedByTheOwner) {
  FakeCluster cluster;
  Node a(cluster, "a");
  const auto first = a.store.put("mail", "m1", "hello");
  EXPECT_EQ(first.result, Result::created);
  EXPECT_EQ(first.seq_no, 1u);
  EXPECT_EQ(first.primary_term, 1u);
  EXPECT_EQ(first.version, 1u);

  const auto second = a.store.put("mail", "m1", "hello again");
  EXPECT_EQ(second.result, Result::updated);
  EXPECT_EQ(second.seq_no, 2u);
  EXPECT_EQ(second.version, 2u);

  const auto other = a.store.put("mail", "m2", "other");
  EXPECT_EQ(other.seq_no, 3u);
  EXPECT_EQ(other.version, 1u);

  const auto stored = a.store.get("mail", "m1");
  ASSERT_TRUE(stored);
  EXPECT_EQ(stored->source, "hello again");
  EXPECT_EQ(stored->seq_no, 2u);
  EXPECT_EQ(stored->primary_term, 1u);
  EXPECT_EQ(stored->version, 2u);
  EXPECT_FALSE(a.store.get("mail", "m3"));
  EXPECT_FALSE(a.store.get("news", "m1"));
  EXPECT_EQ(a.changed, (std::vector<std::string>{"mail", "mail", "mail"}));
}

TEST(ServerDocumentStore, ADeleteKeepsTheVersionGoing) {
  FakeCluster cluster;
  Node a(cluster, "a");
  a.store.put("mail", "m1", "hello");
  const auto removed = a.store.remove("mail", "m1");
  EXPECT_EQ(removed.result, Result::deleted);
  EXPECT_EQ(removed.seq_no, 2u);
  EXPECT_EQ(removed.version, 2u);
  EXPECT_FALSE(a.store.get("mail", "m1"));

  const auto missing = a.store.remove("mail", "m1");
  EXPECT_EQ(missing.result, Result::not_found);

  const auto again = a.store.put("mail", "m1", "back");
  EXPECT_EQ(again.result, Result::created);
  EXPECT_EQ(again.version, 3u);
  EXPECT_EQ(again.seq_no, 3u);
}

TEST(ServerDocumentStore, ConditionsAreCheckedByTheOwner) {
  FakeCluster cluster;
  Node a(cluster, "a");
  const auto first = a.store.put("mail", "m1", "hello");

  EXPECT_THROW(a.store.put("mail", "m1", "x", Expect{.if_seq_no = 7, .if_primary_term = 1}), VersionConflict);
  EXPECT_THROW(a.store.put("mail", "m1", "x", Expect{.if_seq_no = first.seq_no, .if_primary_term = 2}), VersionConflict);
  EXPECT_THROW(a.store.put("mail", "m2", "x", Expect{.if_seq_no = 1, .if_primary_term = 1}), VersionConflict);
  EXPECT_THROW(a.store.put("mail", "m1", "x", kCreate), VersionConflict);
  EXPECT_THROW(a.store.remove("mail", "m1", Expect{.if_seq_no = 9, .if_primary_term = 1}), VersionConflict);
  EXPECT_EQ(a.store.get("mail", "m1")->source, "hello");  // nothing written

  const auto matched = a.store.put("mail", "m1", "matched", Expect{.if_seq_no = first.seq_no, .if_primary_term = first.primary_term});
  EXPECT_EQ(matched.result, Result::updated);
  EXPECT_EQ(a.store.put("mail", "m2", "new", kCreate).result, Result::created);
  a.store.remove("mail", "m2");
  EXPECT_EQ(a.store.put("mail", "m2", "newer", kCreate).result, Result::created);
}

TEST(ServerDocumentStore, OnlyTheOwnerWrites) {
  FakeCluster cluster;
  Node a(cluster, "a"), b(cluster, "b");
  a.store.put("mail", "m1", "hello");
  EXPECT_THROW(b.store.put("mail", "m2", "x"), NotOwner);
  EXPECT_THROW(b.store.remove("mail", "m1"), NotOwner);
  EXPECT_EQ(b.store.get("mail", "m1")->source, "hello");       // any node reads
  EXPECT_EQ(b.store.put("news", "n1", "x").primary_term, 1u);  // another index's owner
}

TEST(ServerDocumentStore, AClaimTakesTheIndexAsAWriteWould) {
  FakeCluster cluster;
  Node a(cluster, "a"), b(cluster, "b");
  a.store.claim("mail");
  EXPECT_THROW(b.store.claim("mail"), NotOwner);
  EXPECT_THROW(b.store.put("mail", "m1", "x"), NotOwner);
  EXPECT_EQ(a.store.put("mail", "m1", "x").seq_no, 1u);
  EXPECT_THROW(a.store.claim("Mail"), std::invalid_argument);
}

TEST(ServerDocumentStore, AClearRemovesTheIndexsKeysOnItsOwner) {
  FakeCluster cluster;
  Node a(cluster, "a"), b(cluster, "b");
  for (int i = 0; i < 1200; ++i) a.store.put("mail", "m" + std::to_string(i), "x");  // past one batch of removals
  a.store.put("mailbox", "k", "kept");
  a.fake.commit({fintan::store::RegisterOp::put("mail/mapping/1", "{}", {})});  // the server's own key under the name
  EXPECT_THROW(b.store.clear("mail"), NotOwner);

  const auto before = cluster.commits();
  a.store.clear("mail");
  EXPECT_EQ(cluster.commits() - before, 3u);  // 2400 documents' and log entries' keys, a term and a mapping: batches of 1000
  EXPECT_TRUE(a.fake.list("mail/").empty());
  EXPECT_FALSE(a.store.get("mail", "m1"));
  std::string cursor;
  EXPECT_TRUE(pull(a.store, cursor).empty());
  EXPECT_EQ(a.store.get("mailbox", "k")->source, "kept");

  const auto again = a.store.put("mail", "m1", "new");  // the log starts again
  EXPECT_EQ(again.result, Result::created);
  EXPECT_EQ(again.seq_no, 1u);
  EXPECT_EQ(again.version, 1u);
  cursor.clear();
  EXPECT_EQ(pull(a.store, cursor), (std::vector<std::string>{"m1@1:new"}));
  a.store.clear("empty");  // an index with no keys
}

TEST(ServerDocumentStore, ABatchIsOneCommitAndEachEditSeesThoseBefore) {
  FakeCluster cluster;
  Node a(cluster, "a");
  a.store.put("mail", "old", "before");
  a.changed.clear();
  const auto before = cluster.commits();
  const auto attempts =
      a.store.write("mail", {Edit{"m1", "one", {}}, Edit{"m1", "twice", kCreate}, Edit{"m1", "again", Expect{.if_seq_no = 2, .if_primary_term = 1}},
                             Edit{"gone", std::nullopt, {}}, Edit{"", "no id", {}}, Edit{"old", std::nullopt, {}}, Edit{"old", "back", kCreate}});
  EXPECT_EQ(told(attempts),
            (std::vector<std::string>{"created@2 v1", "conflict", "updated@3 v2", "not_found@0 v0", "invalid", "deleted@4 v2", "created@5 v3"}));
  EXPECT_EQ(cluster.commits() - before, 1u);
  EXPECT_EQ(a.changed, (std::vector<std::string>{"mail"}));
  EXPECT_EQ(a.store.get("mail", "m1")->source, "again");
  EXPECT_EQ(a.store.get("mail", "old")->source, "back");
  EXPECT_EQ(a.store.put("mail", "m2", "next").seq_no, 6u);
}

TEST(ServerDocumentStore, ABatchPutsItsSourcesTogetherAndOneThatFailsFailsItsEdit) {
  FakeCluster cluster;
  Node a(cluster, "a");
  a.store.put("mail", "m1", "one");
  const std::string large((1u << 24) + 1, 'x');  // past the store's bound
  const auto before = cluster.put_batches().size();
  const auto attempts = a.store.write(
      "mail", {Edit{"m2", "two", {}}, Edit{"m3", large, {}}, Edit{"m1", std::nullopt, {}}, Edit{"m3", "three", kCreate}, Edit{"m2", large, kCreate}});
  EXPECT_EQ(told(attempts), (std::vector<std::string>{"created@2 v1", "invalid", "deleted@3 v2", "created@4 v1", "conflict"}));
  EXPECT_EQ(std::vector<std::size_t>(cluster.put_batches().begin() + static_cast<std::ptrdiff_t>(before), cluster.put_batches().end()),
            (std::vector<std::size_t>{4}));
  EXPECT_EQ(a.store.get("mail", "m2")->source, "two");
  EXPECT_EQ(a.store.get("mail", "m3")->source, "three");
}

TEST(ServerDocumentStore, ABatchWhoseCommitFailsFailsEachEditInIt) {
  FakeCluster cluster;
  Node a(cluster, "a"), b(cluster, "b");
  a.store.put("mail", "m1", "one");
  a.changed.clear();
  cluster.lose_next_commit_reply();
  const std::vector<Edit> edits{Edit{"m1", "x", kCreate}, Edit{"m2", "two", {}}, Edit{"m3", std::nullopt, {}}, Edit{"m4", "four", {}}};
  EXPECT_EQ(told(a.store.write("mail", edits)), (std::vector<std::string>{"conflict", "unavailable", "not_found@0 v0", "unavailable"}));
  EXPECT_EQ(a.store.put("mail", "m5", "five").seq_no, 4u);  // the _seq_nos of writes that may stand are not used again

  EXPECT_THROW(b.store.write("mail", edits), NotOwner);
  EXPECT_THROW(a.store.write("mail", std::vector<Edit>(DocumentStore::kWriteBatch + 1, Edit{"m", "x", {}})), std::invalid_argument);
  const auto before = cluster.commits();
  EXPECT_TRUE(a.store.write("mail", {}).empty());
  EXPECT_EQ(told(a.store.write("mail", {Edit{"none", std::nullopt, {}}})), (std::vector<std::string>{"not_found@0 v0"}));
  EXPECT_EQ(cluster.commits(), before);  // nothing to write, no commit
}

TEST(ServerDocumentStore, ANewOwnerCarriesTheOrderOnUnderItsEpoch) {
  FakeCluster cluster;
  Node a(cluster, "a"), b(cluster, "b");
  a.store.put("mail", "m1", "one");
  a.store.put("mail", "m2", "two");
  cluster.take_over("mail", "b");

  const auto moved = b.store.put("mail", "m1", "three");
  EXPECT_EQ(moved.seq_no, 3u);
  EXPECT_EQ(moved.primary_term, 2u);
  EXPECT_EQ(moved.version, 2u);
  EXPECT_THROW(a.store.put("mail", "m2", "late"), NotOwner);  // a's lease no longer stands
  EXPECT_EQ(a.store.get("mail", "m1")->primary_term, 2u);
}

TEST(ServerDocumentStore, AStaleOwnersLateWriteIsIgnored) {
  FakeCluster cluster;
  Node a(cluster, "a"), b(cluster, "b");
  a.store.put("mail", "m1", "one");
  cluster.take_over("mail", "b");
  b.store.put("mail", "m2", "two");  // epoch 2 starts at 2

  // What a cut-off a would have written at epoch 1, arriving late: seq 2 for m1, under the wrong epoch.
  const auto stale = a.fake.put("stale");
  const std::string hex = "6d31";  // "m1"
  a.fake.commit({fintan::store::RegisterOp::put("mail/doc/" + hex + "/00000000000000000002/00000000000000000001", "2 0 " + stale, {stale}),
                 fintan::store::RegisterOp::put("mail/log/00000000000000000002/00000000000000000001", hex + " put 2 " + stale, {stale})});

  EXPECT_EQ(b.store.get("mail", "m1")->source, "one");
  std::string cursor;
  EXPECT_EQ(pull(b.store, cursor), (std::vector<std::string>{"m1@1:one", "m2@2:two"}));
  std::string from_start = "0";
  EXPECT_EQ(pull(b.store, from_start), (std::vector<std::string>{"m1@1:one", "m2@2:two"}));
}

TEST(ServerDocumentStore, TheLogFromACursorInOrder) {
  FakeCluster cluster;
  Node a(cluster, "a");
  a.store.put("mail", "m1", "one");
  a.store.put("mail", "m2", "two");
  a.store.remove("mail", "m1");
  a.store.put("mail", "m3", "three");

  std::string cursor = "0";
  EXPECT_EQ(pull(a.store, cursor, 3), (std::vector<std::string>{"m1@1:one", "m2@2:two", "m1@3:<removed>", "m3@4:three"}));
  EXPECT_EQ(cursor, "4");
  EXPECT_TRUE(pull(a.store, cursor).empty());
  EXPECT_EQ(cursor, "4");

  a.store.put("mail", "m2", "two again");
  EXPECT_EQ(pull(a.store, cursor), (std::vector<std::string>{"m2@5:two again"}));
  EXPECT_EQ(cursor, "5");
}

TEST(ServerDocumentStore, FromTheStartItWalksTheDocumentsThenTheLog) {
  FakeCluster cluster;
  Node a(cluster, "a");
  std::string empty;
  EXPECT_TRUE(pull(a.store, empty).empty());

  for (const char* id : {"m1", "m2", "m3", "m4"}) a.store.put("mail", id, std::string("v1 ") + id);
  a.store.remove("mail", "m2");
  a.store.put("mail", "m3", "v2 m3");

  // The walk answers the live documents at their versions, two at a time; a write in its middle is answered by the log.
  auto first = a.store.changes_since("mail", "", 2);
  ASSERT_EQ(first.changes.size(), 2u);
  EXPECT_EQ(first.changes[0].id, "m1");
  EXPECT_EQ(first.changes[1].id, "m3");
  EXPECT_EQ(first.changes[1].version, 6u);
  a.store.put("mail", "m5", "v1 m5");
  std::string cursor = first.next;
  EXPECT_EQ(pull(a.store, cursor, 2), (std::vector<std::string>{"m4@4:v1 m4", "m5@7:v1 m5"}));
  EXPECT_EQ(cursor, "7");
}

// A source the store does not return is unavailable, not an error: at persisted its holders may be away. A walk from the
// first change, as a rebuild pulls, refuses rather than answer the documents without it.
TEST(ServerDocumentStore, ASourceTheStoreDoesNotReturnIsUnavailable) {
  FakeCluster cluster;
  Node a(cluster, "a");
  a.store.put("mail", "m1", "one");
  cluster.hide_objects();
  EXPECT_THROW(a.store.changes_since("mail", "", 10), fintan::store::Unavailable);
  EXPECT_THROW(a.store.get("mail", "m1"), fintan::store::Unavailable);
  cluster.bring_back_objects();
  EXPECT_EQ(a.store.changes_since("mail", "", 10).changes.size(), 1u);
}

// A page of hits costs the store one list and one get, however many hits and indexes it holds (ceiling 3), and each is
// answered as get answers it, in the page's order: a deleted or missing document none, a source not returned Unavailable.
TEST(ServerDocumentStore, APageOfHitsIsOneListAndOneGet) {
  FakeCluster cluster;
  Node a(cluster, "a");
  for (const auto* id : {"m1", "m2", "m3", "m4"}) a.store.put("mail", id, std::string("mail ") + id);
  a.store.put("news", "n1", "news n1");
  a.store.put("mail", "m2", "mail m2 again");
  a.store.remove("mail", "m3");
  const std::vector<std::pair<std::string, std::string>> page{{"mail", "m2"}, {"news", "n1"}, {"mail", "m3"}, {"mail", "gone"},
                                                              {"mail", "m1"}, {"news", "m1"}, {"mail", "m4"}};

  const auto before = cluster.trips();
  const auto got = a.store.get_many(page);
  EXPECT_EQ(cluster.trips().lists - before.lists, 1u);
  EXPECT_EQ(cluster.trips().gets - before.gets, 1u);
  ASSERT_EQ(got.size(), page.size());
  for (std::size_t at = 0; at < page.size(); ++at) {
    const auto one = a.store.get(page[at].first, page[at].second);
    ASSERT_EQ(got[at].has_value(), one.has_value()) << page[at].second;
    if (!one) continue;
    EXPECT_EQ(got[at]->source, one->source);
    EXPECT_EQ(got[at]->seq_no, one->seq_no);
    EXPECT_EQ(got[at]->primary_term, one->primary_term);
    EXPECT_EQ(got[at]->version, one->version);
  }
  EXPECT_EQ(got[0]->source, "mail m2 again");
  EXPECT_FALSE(got[2]);  // deleted
  EXPECT_EQ(got[4]->source, "mail m1");

  cluster.hide_objects();
  EXPECT_THROW(a.store.get_many(page), fintan::store::Unavailable);
  cluster.bring_back_objects();
}

TEST(ServerDocumentStore, AnyIdBytes) {
  FakeCluster cluster;
  Node a(cluster, "a");
  const std::string odd("a/b\0c", 5);
  a.store.put("mail", odd, "odd");
  a.store.put("mail", "a", "short");
  EXPECT_EQ(a.store.get("mail", odd)->source, "odd");
  EXPECT_EQ(a.store.get("mail", "a")->source, "short");
  std::string cursor;
  EXPECT_EQ(pull(a.store, cursor).size(), 2u);
}

TEST(ServerDocumentStore, ACallersMistakeIsRefused) {
  FakeCluster cluster;
  Node a(cluster, "a");
  EXPECT_THROW(a.store.put("Mail", "m1", "x"), std::invalid_argument);
  EXPECT_THROW(a.store.put("mail", "", "x"), std::invalid_argument);
  EXPECT_THROW(a.store.put("mail", std::string(257, 'x'), "x"), std::invalid_argument);
  EXPECT_NO_THROW(a.store.put("mail", std::string(256, 'x'), "x"));
  EXPECT_THROW(a.store.get("mail", ""), std::invalid_argument);
  EXPECT_THROW(a.store.changes_since("mail", "walk/zz", 10), std::invalid_argument);
  EXPECT_THROW(a.store.changes_since("mail", "x", 10), std::invalid_argument);
  EXPECT_THROW(a.store.changes_since("mail", "0", 0), std::invalid_argument);
}
