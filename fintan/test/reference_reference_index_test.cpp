//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "fintan/reference/reference_index.h"

// The reference index: documents by version, term, match and bool queries, BM25 and the window.

using fintan::query::Bool;
using fintan::query::Match;
using fintan::query::Query;
using fintan::query::Term;
using fintan::reference::PutOutcome;
using fintan::reference::ReferenceIndex;
using fintan::reference::RemoveOutcome;
using fintan::reference::Results;
using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;

namespace {

Field field(std::string name, FieldType type) {
  Field out;
  out.name = std::move(name);
  out.type = type;
  return out;
}

Schema mail_schema() {
  Field subject = field("subject", FieldType::kText);
  subject.analyser.stemming = fintan::analysis::Stemming::kEnglish;
  Field tag = field("tag", FieldType::kKeyword);
  tag.fold_keyword = true;
  return Schema({field("body", FieldType::kText), subject, tag, field("size", FieldType::kNumber)});
}

Document doc(std::string id, std::uint64_t version, std::string body) { return Document{std::move(id), version, {{"body", std::move(body)}}}; }

Query term(std::string field, std::string value) { return Query{Term{std::move(field), std::move(value)}}; }
Query match(std::string field, std::string text) { return Query{Match{std::move(field), std::move(text)}}; }

std::vector<std::string> ids(const Results& results) {
  std::vector<std::string> out;
  for (const auto& hit : results.hits) out.push_back(hit.id);
  return out;
}

// Lucene's BM25 for one term, from the statistics the test states.
double bm25(double documents, double holding, double frequency, double length, double average_length) {
  const double idf = std::log(1 + (documents - holding + 0.5) / (holding + 0.5));
  const double norm = fintan::reference::kBm25K1 * (1 - fintan::reference::kBm25B + fintan::reference::kBm25B * length / average_length);
  return idf * frequency / (frequency + norm);
}

}  // namespace

TEST(ReferenceIndex, PutGetAndRemoveFollowTheHostsVersion) {
  ReferenceIndex index(mail_schema());
  EXPECT_EQ(index.put(doc("a", 5, "first")), PutOutcome::kAdded);
  EXPECT_EQ(index.put(doc("a", 4, "older")), PutOutcome::kStale);
  ASSERT_TRUE(index.get("a").has_value());
  EXPECT_EQ(index.get("a")->values, doc("a", 5, "first").values);
  EXPECT_EQ(index.put(doc("a", 5, "replay")), PutOutcome::kReplaced);
  EXPECT_EQ(index.put(doc("a", 6, "newer")), PutOutcome::kReplaced);
  ASSERT_TRUE(index.get("a").has_value());
  EXPECT_EQ(index.get("a")->version, 6u);
  EXPECT_EQ(index.size(), 1u);

  EXPECT_EQ(index.remove("a", 5), RemoveOutcome::kStale);
  EXPECT_EQ(index.remove("a", 6), RemoveOutcome::kRemoved);
  EXPECT_EQ(index.size(), 0u);
  EXPECT_FALSE(index.get("a").has_value());
  EXPECT_EQ(index.remove("a", 9), RemoveOutcome::kAbsent);
  // The removal's version is remembered: an older put stays out, a newer one comes back.
  EXPECT_EQ(index.put(doc("a", 8, "late")), PutOutcome::kStale);
  EXPECT_EQ(index.put(doc("a", 10, "back")), PutOutcome::kAdded);
  EXPECT_EQ(index.size(), 1u);
}

TEST(ReferenceIndex, PutRefusesADocumentTheSchemaRefuses) {
  ReferenceIndex index(mail_schema());
  EXPECT_THROW(index.put(Document{"a", 1, {{"cc", std::string("x")}}}), std::invalid_argument);
  EXPECT_EQ(index.size(), 0u);
}

TEST(ReferenceIndex, ATermMatchesTheIndexedTermAsGiven) {
  ReferenceIndex index(mail_schema());
  index.put(doc("a", 1, "The quick fox"));
  index.put(doc("b", 1, "the lazy dog"));
  EXPECT_EQ(ids(index.search(term("body", "fox"), 0, 10)), std::vector<std::string>{"a"});
  EXPECT_TRUE(index.search(term("body", "Fox"), 0, 10).hits.empty());
  EXPECT_EQ(index.search(term("body", "the"), 0, 10).total, 2u);
  EXPECT_TRUE(index.search(term("nowhere", "fox"), 0, 10).hits.empty());
}

TEST(ReferenceIndex, AMatchIsAnalysedByTheFieldsOwnAnalyser) {
  ReferenceIndex index(mail_schema());
  index.put(Document{"a", 1, {{"subject", std::string("Running late")}}});
  index.put(Document{"b", 1, {{"subject", std::string("runs")}}});
  index.put(Document{"c", 1, {{"subject", std::string("walking")}}});
  const auto results = index.search(match("subject", "RUN"), 0, 10);
  EXPECT_EQ(results.total, 2u);
  EXPECT_EQ(ids(results), (std::vector<std::string>{"b", "a"}));  // the shorter field scores higher
}

TEST(ReferenceIndex, AKeywordIsOneTermFoldedAsItsFieldFolds) {
  ReferenceIndex index(mail_schema());
  index.put(Document{"a", 1, {{"tag", std::string("Inbox Work")}}});
  index.put(Document{"b", 1, {{"tag", std::string("inbox")}}});
  EXPECT_EQ(ids(index.search(term("tag", "INBOX WORK"), 0, 10)), std::vector<std::string>{"a"});
  EXPECT_EQ(ids(index.search(match("tag", "Inbox"), 0, 10)), std::vector<std::string>{"b"});
  EXPECT_TRUE(index.search(term("tag", "work"), 0, 10).hits.empty());
}

TEST(ReferenceIndex, ATermOrMatchOnANumberIsRefused) {
  ReferenceIndex index(mail_schema());
  EXPECT_THROW(index.search(term("size", "1"), 0, 10), std::invalid_argument);
  EXPECT_THROW(index.search(match("size", "1"), 0, 10), std::invalid_argument);
}

TEST(ReferenceIndex, ScoresAreLucenesBm25) {
  ReferenceIndex index(mail_schema());
  index.put(doc("a", 1, "the quick fox"));
  index.put(doc("b", 1, "the lazy dog"));
  index.put(doc("c", 1, "the fox and the fox"));
  index.put(Document{"d", 1, {{"tag", std::string("x")}}});  // holds no body: not counted for it
  const auto results = index.search(term("body", "fox"), 0, 10);
  ASSERT_EQ(results.hits.size(), 2u);
  const double average = 11.0 / 3;
  EXPECT_EQ(results.hits[0].id, "c");
  EXPECT_NEAR(results.hits[0].score, bm25(3, 2, 2, 5, average), 1e-12);
  EXPECT_EQ(results.hits[1].id, "a");
  EXPECT_NEAR(results.hits[1].score, bm25(3, 2, 1, 3, average), 1e-12);

  // A match sums its terms' scores; a removed document leaves the statistics.
  const auto both = index.search(match("body", "quick fox"), 0, 10);
  ASSERT_EQ(both.hits.size(), 2u);
  EXPECT_EQ(both.hits[0].id, "a");
  EXPECT_NEAR(both.hits[0].score, bm25(3, 2, 1, 3, average) + bm25(3, 1, 1, 3, average), 1e-12);
  index.remove("b", 1);
  const auto after = index.search(term("body", "fox"), 0, 10);
  ASSERT_EQ(after.hits.size(), 2u);
  EXPECT_NEAR(after.hits[1].score, bm25(2, 2, 1, 3, 8.0 / 2), 1e-12);
}

TEST(ReferenceIndex, AKeywordHasNoLengthNormalisation) {
  ReferenceIndex index(mail_schema());
  index.put(Document{"a", 1, {{"tag", std::string("x")}}});
  index.put(Document{"b", 1, {{"tag", std::string("x")}, {"tag", std::string("y")}, {"tag", std::string("z")}}});
  index.put(Document{"c", 1, {{"tag", std::string("y")}}});
  const auto results = index.search(term("tag", "x"), 0, 10);
  ASSERT_EQ(results.hits.size(), 2u);
  EXPECT_DOUBLE_EQ(results.hits[0].score, results.hits[1].score);
  EXPECT_EQ(ids(results), (std::vector<std::string>{"a", "b"}));  // a tie goes by id
  EXPECT_NEAR(results.hits[0].score, std::log(1 + (3 - 2 + 0.5) / (2 + 0.5)) / (1 + fintan::reference::kBm25K1), 1e-12);
}

TEST(ReferenceIndex, BoolCombinesMustShouldAndMustNot) {
  ReferenceIndex index(mail_schema());
  index.put(doc("a", 1, "red apple"));
  index.put(doc("b", 1, "green apple"));
  index.put(doc("c", 1, "red cherry"));
  index.put(doc("d", 1, "green pear"));

  EXPECT_EQ(ids(index.search(Query{Bool{{term("body", "apple"), term("body", "red")}, {}, {}, {}}}, 0, 10)), std::vector<std::string>{"a"});
  EXPECT_EQ(ids(index.search(Query{Bool{{term("body", "apple")}, {}, {term("body", "red")}, {}}}, 0, 10)), std::vector<std::string>{"b"});
  // Should alone needs one; with a must, should only adds to the score.
  EXPECT_EQ(index.search(Query{Bool{{}, {term("body", "red"), term("body", "pear")}, {}, {}}}, 0, 10).total, 3u);
  const auto ranked = index.search(Query{Bool{{term("body", "apple")}, {term("body", "green")}, {}, {}}}, 0, 10);
  EXPECT_EQ(ids(ranked), (std::vector<std::string>{"b", "a"}));
  // minimum_should_match counts clauses.
  EXPECT_EQ(ids(index.search(Query{Bool{{}, {term("body", "red"), term("body", "apple"), term("body", "pear")}, {}, 2}}, 0, 10)),
            std::vector<std::string>{"a"});
  // A minimum of 0 makes the should clauses optional: every document, scored by those that match.
  const auto optional = index.search(Query{Bool{{}, {term("body", "pear")}, {}, 0}}, 0, 10);
  ASSERT_EQ(optional.total, 4u);
  EXPECT_EQ(optional.hits[0].id, "d");
  // Only must_not: every other document, scoring 0.
  const auto rest = index.search(Query{Bool{{}, {}, {term("body", "apple")}, {}}}, 0, 10);
  ASSERT_EQ(ids(rest), (std::vector<std::string>{"c", "d"}));
  EXPECT_EQ(rest.hits[0].score, 0.0);
}

TEST(ReferenceIndex, TheWindowTakesFromThenSize) {
  ReferenceIndex index(mail_schema());
  for (const char* id : {"e", "b", "d", "a", "c"}) index.put(doc(id, 1, "same words"));
  const auto all = index.search(term("body", "same"), 0, 10);
  EXPECT_EQ(ids(all), (std::vector<std::string>{"a", "b", "c", "d", "e"}));
  const auto page = index.search(term("body", "same"), 1, 2);
  EXPECT_EQ(page.total, 5u);
  EXPECT_EQ(ids(page), (std::vector<std::string>{"b", "c"}));
  EXPECT_TRUE(index.search(term("body", "same"), 5, 2).hits.empty());
  EXPECT_EQ(index.search(term("body", "same"), 9, 2).total, 5u);
}
