//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "fintan/reference/reference_index.h"

// The reference index: documents by version, term, match and bool queries, BM25 and the window.

using fintan::query::Bool;
using fintan::query::Bound;
using fintan::query::Exists;
using fintan::query::Fuzzy;
using fintan::query::Ids;
using fintan::query::Match;
using fintan::query::MatchAll;
using fintan::query::Phrase;
using fintan::query::PhrasePrefix;
using fintan::query::Prefix;
using fintan::query::Query;
using fintan::query::Range;
using fintan::query::Regexp;
using fintan::query::Term;
using fintan::query::Wildcard;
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
  return Schema({field("body", FieldType::kText), subject, tag, field("size", FieldType::kNumber), field("sent", FieldType::kTime)});
}

Document doc(std::string id, std::uint64_t version, std::string body) { return Document{std::move(id), version, {{"body", std::move(body)}}}; }

Query term(std::string field, std::string value) { return Query{Term{std::move(field), std::move(value)}}; }
Query match(std::string field, std::string text) { return Query{Match{std::move(field), std::move(text)}}; }

std::vector<std::string> ids(const Results& results) {
  std::vector<std::string> out;
  for (const auto& hit : results.hits) out.push_back(hit.id);
  return out;
}

// The best hit's score, or -1 when nothing matched.
double top_score(const Results& results) { return results.hits.empty() ? -1 : results.hits[0].score; }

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

TEST(ReferenceIndex, BoolCombinesMustFilterShouldAndMustNot) {
  ReferenceIndex index(mail_schema());
  index.put(doc("a", 1, "red apple"));
  index.put(doc("b", 1, "green apple"));
  index.put(doc("c", 1, "red cherry"));
  index.put(doc("d", 1, "green pear"));
  const auto search = [&](Bool node) { return index.search(Query{std::move(node)}, 0, 10); };

  Bool both;
  both.must = {term("body", "apple"), term("body", "red")};
  EXPECT_EQ(ids(search(both)), std::vector<std::string>{"a"});
  Bool excluded;
  excluded.must = {term("body", "apple")};
  excluded.must_not = {term("body", "red")};
  EXPECT_EQ(ids(search(excluded)), std::vector<std::string>{"b"});

  // Should alone needs one; with a must, should only adds to the score.
  Bool either;
  either.should = {term("body", "red"), term("body", "pear")};
  EXPECT_EQ(search(either).total, 3u);
  Bool ranked;
  ranked.must = {term("body", "apple")};
  ranked.should = {term("body", "green")};
  EXPECT_EQ(ids(search(ranked)), (std::vector<std::string>{"b", "a"}));

  // minimum_should_match counts clauses.
  Bool two;
  two.should = {term("body", "red"), term("body", "apple"), term("body", "pear")};
  two.minimum_should_match = 2;
  EXPECT_EQ(ids(search(two)), std::vector<std::string>{"a"});
  // A minimum of 0 makes the should clauses optional: every document, scored by those that match.
  Bool optional;
  optional.should = {term("body", "pear")};
  optional.minimum_should_match = 0;
  const auto all = search(optional);
  ASSERT_EQ(all.total, 4u);
  EXPECT_EQ(all.hits[0].id, "d");

  // A filter restricts and does not score; with one, should is optional.
  Bool filtered;
  filtered.filter = {term("body", "apple")};
  filtered.should = {term("body", "green")};
  const auto kept = search(filtered);
  ASSERT_EQ(ids(kept), (std::vector<std::string>{"b", "a"}));
  EXPECT_EQ(kept.hits[1].score, 0.0);
  EXPECT_DOUBLE_EQ(kept.hits[0].score, index.search(term("body", "green"), 0, 10).hits[0].score);

  // Only must_not: every other document, scoring 0.
  Bool rest;
  rest.must_not = {term("body", "apple")};
  const auto others = search(rest);
  ASSERT_EQ(ids(others), (std::vector<std::string>{"c", "d"}));
  EXPECT_EQ(others.hits[0].score, 0.0);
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

TEST(ReferenceIndex, APhraseNeedsItsWordsInOrderWithNoGap) {
  ReferenceIndex index(mail_schema());
  index.put(doc("a", 1, "the quick brown fox"));
  index.put(doc("b", 1, "brown the quick"));
  index.put(doc("c", 1, "quick fox brown"));
  index.put(Document{"d", 1, {{"body", std::string("so quick")}, {"body", std::string("brown")}}});
  const auto phrase = [](std::string text) { return Query{Phrase{"body", std::move(text)}}; };
  EXPECT_EQ(ids(index.search(phrase("Quick Brown"), 0, 10)), std::vector<std::string>{"a"});  // analysed; no phrase across values
  EXPECT_EQ(ids(index.search(phrase("the quick"), 0, 10)), (std::vector<std::string>{"b", "a"}));
  EXPECT_TRUE(index.search(phrase("fox quick"), 0, 10).hits.empty());
  EXPECT_TRUE(index.search(phrase("..."), 0, 10).hits.empty());

  // Lucene's score: the sum of the terms' idf, times BM25's saturation of the phrase's frequency.
  const auto results = index.search(phrase("quick brown"), 0, 10);
  ASSERT_EQ(results.hits.size(), 1u);
  const double idf_quick = std::log(1 + (4 - 4 + 0.5) / (4 + 0.5)), idf_brown = std::log(1 + (4 - 4 + 0.5) / (4 + 0.5));
  const double norm = fintan::reference::kBm25K1 * (1 - fintan::reference::kBm25B + fintan::reference::kBm25B * 4 / (13.0 / 4));
  EXPECT_NEAR(results.hits[0].score, (idf_quick + idf_brown) / (1 + norm), 1e-12);
}

TEST(ReferenceIndex, APhrasePrefixsLastWordStandsForTheTermsItBegins) {
  ReferenceIndex index(mail_schema());
  index.put(doc("a", 1, "the quick brown fox"));
  index.put(doc("b", 1, "quick brownie bake"));
  index.put(doc("c", 1, "quick bread"));
  index.put(doc("d", 1, "brown quick"));
  index.put(Document{"e", 1, {{"tag", std::string("Inbox Work")}}});
  const auto hits = [&](std::string field, std::string text, std::size_t most) {
    auto out = ids(index.search(Query{PhrasePrefix{std::move(field), std::move(text), most}}, 0, 10));
    std::sort(out.begin(), out.end());
    return out;
  };
  EXPECT_EQ(hits("body", "Quick BR", 50), (std::vector<std::string>{"a", "b", "c"}));
  EXPECT_EQ(hits("body", "quick br", 1), std::vector<std::string>{"c"});  // the first term in byte order: bread
  EXPECT_EQ(hits("body", "quick brown", 50), (std::vector<std::string>{"a", "b"}));
  EXPECT_EQ(hits("body", "qui", 50), (std::vector<std::string>{"a", "b", "c", "d"}));
  EXPECT_TRUE(hits("body", "fox qu", 50).empty());
  EXPECT_TRUE(hits("body", "...", 50).empty());
  EXPECT_TRUE(hits("body", "quick", 0).empty());
  EXPECT_EQ(hits("tag", "INBOX W", 50), std::vector<std::string>{"e"});  // a keyword's whole value, folded
  EXPECT_TRUE(hits("tag", "work", 50).empty());
  EXPECT_TRUE(hits("nowhere", "quick", 50).empty());

  // Scored as a phrase whose idf sums every term the last word stands for: bread (c), brown (a, d), brownie (b).
  const auto results = index.search(Query{PhrasePrefix{"body", "quick br", 50}}, 0, 10);
  const auto idf = [](double holding) { return std::log(1 + (4 - holding + 0.5) / (holding + 0.5)); };
  const double norm = fintan::reference::kBm25K1 * (1 - fintan::reference::kBm25B + fintan::reference::kBm25B * 2 / (11.0 / 4));
  const auto c = std::find_if(results.hits.begin(), results.hits.end(), [](const auto& hit) { return hit.id == "c"; });
  ASSERT_NE(c, results.hits.end());
  EXPECT_NEAR(c->score, (idf(4) + idf(1) + idf(2) + idf(1)) / (1 + norm), 1e-12);
  EXPECT_THROW(index.search(Query{PhrasePrefix{"body", "quick", fintan::query::kMaxExpansions + 1}}, 0, 10), std::invalid_argument);
}

TEST(ReferenceIndex, PrefixWildcardRegexpAndFuzzyMatchTermsAndScoreOne) {
  ReferenceIndex index(mail_schema());
  index.put(doc("a", 1, "quick fox"));
  index.put(doc("b", 1, "quack"));
  index.put(doc("c", 1, "slow dog"));
  index.put(Document{"d", 1, {{"tag", std::string("Inbox Work")}}});
  const auto hits = [&](Query query) { return ids(index.search(query, 0, 10)); };

  EXPECT_EQ(hits(Query{Prefix{"body", "qu"}}), (std::vector<std::string>{"a", "b"}));
  EXPECT_EQ(top_score(index.search(Query{Prefix{"body", "qu"}}, 0, 10)), 1.0);
  EXPECT_TRUE(hits(Query{Prefix{"body", "Qu"}}).empty());                       // a text field's terms, not analysed
  EXPECT_EQ(hits(Query{Prefix{"tag", "INB"}}), std::vector<std::string>{"d"});  // folded as the keyword was
  EXPECT_EQ(hits(Query{Wildcard{"body", "qu?ck"}}), (std::vector<std::string>{"a", "b"}));
  EXPECT_EQ(hits(Query{Wildcard{"tag", "*WORK"}}), std::vector<std::string>{"d"});
  EXPECT_EQ(hits(Query{Regexp{"body", "qu[b-i]ck"}}), std::vector<std::string>{"a"});
  EXPECT_TRUE(hits(Query{Regexp{"tag", "INBOX.*"}}).empty());  // a regexp is never folded
  EXPECT_EQ(hits(Query{Fuzzy{"body", "quik", 1, 0, true}}), std::vector<std::string>{"a"});
  EXPECT_EQ(hits(Query{Fuzzy{"body", "quick", 2, 0, true}}), (std::vector<std::string>{"a", "b"}));
  EXPECT_EQ(hits(Query{Fuzzy{"body", "dig", 1, 0, true}}), std::vector<std::string>{"c"});
  EXPECT_TRUE(hits(Query{Fuzzy{"body", "dig", 1, 2, true}}).empty());  // "di" must stand
  EXPECT_EQ(hits(Query{Fuzzy{"tag", "INBOX WROK", 1, 0, true}}), std::vector<std::string>{"d"});
  EXPECT_THROW(index.search(Query{Fuzzy{"body", "quick", 3, 0, true}}, 0, 10), std::invalid_argument);
  EXPECT_THROW(index.search(Query{Regexp{"body", "(qu"}}, 0, 10), std::invalid_argument);
}

TEST(ReferenceIndex, ARangeTakesNumbersAndTimesBetweenItsBounds) {
  ReferenceIndex index(mail_schema());
  index.put(Document{"a", 1, {{"size", 10.0}, {"sent", fintan::schema::Time{1000}}}});
  index.put(Document{"b", 1, {{"size", 20.0}}});
  index.put(Document{"c", 1, {{"size", 30.0}, {"size", 5.0}}});
  index.put(doc("d", 1, "no size"));
  const auto hits = [&](Range range) { return ids(index.search(Query{std::move(range)}, 0, 10)); };

  EXPECT_EQ(hits({"size", Bound{20, true}, {}}), (std::vector<std::string>{"b", "c"}));
  EXPECT_EQ(hits({"size", Bound{10, false}, Bound{30, false}}), std::vector<std::string>{"b"});
  EXPECT_EQ(hits({"size", {}, Bound{10, true}}), (std::vector<std::string>{"a", "c"}));  // any value of the field
  EXPECT_EQ(hits({"size", {}, {}}), (std::vector<std::string>{"a", "b", "c"}));
  EXPECT_EQ(hits({"sent", Bound{999, true}, Bound{1000, true}}), std::vector<std::string>{"a"});
  EXPECT_EQ(top_score(index.search(Query{Range{"size", Bound{20, true}, {}}}, 0, 10)), 1.0);
  EXPECT_TRUE(hits({"nowhere", {}, {}}).empty());
}

TEST(ReferenceIndex, MatchAllMatchesEveryDocumentScoringOne) {
  ReferenceIndex index(mail_schema());
  index.put(doc("a", 1, "x"));
  index.put(Document{"b", 1, {{"tag", std::string("x")}}});
  index.remove("b", 2);
  index.put(doc("c", 1, "y"));
  const auto all = index.search(Query{MatchAll{}}, 0, 10);
  EXPECT_EQ(ids(all), (std::vector<std::string>{"a", "c"}));
  EXPECT_EQ(top_score(all), 1.0);
  // A bool requiring nothing matches the same documents, scoring 0.
  EXPECT_EQ(top_score(index.search(Query{Bool{}}, 0, 10)), 0.0);
}

TEST(ReferenceIndex, ExistsAndIdsScoreOne) {
  ReferenceIndex index(mail_schema());
  index.put(doc("a", 1, "x"));
  index.put(Document{"b", 1, {{"tag", std::string("x")}}});
  index.put(doc("c", 1, "y"));
  EXPECT_EQ(ids(index.search(Query{Exists{"tag"}}, 0, 10)), std::vector<std::string>{"b"});
  EXPECT_EQ(ids(index.search(Query{Exists{"body"}}, 0, 10)), (std::vector<std::string>{"a", "c"}));
  const auto by_id = index.search(Query{Ids{{"c", "a", "zz"}}}, 0, 10);
  EXPECT_EQ(ids(by_id), (std::vector<std::string>{"a", "c"}));
  EXPECT_EQ(top_score(by_id), 1.0);
}

TEST(ReferenceIndex, AQueryOfTheWrongTypeForItsFieldIsRefused) {
  ReferenceIndex index(mail_schema());
  for (const Query& query :
       {Query{Phrase{"size", "1"}}, Query{PhrasePrefix{"size", "1", 50}}, Query{Prefix{"sent", "1"}}, Query{Wildcard{"size", "1*"}}, Query{Regexp{"size", "1"}},
        Query{Fuzzy{"size", "1", 1, 0, true}}, Query{Range{"body", Bound{1, true}, {}}}, Query{Range{"tag", Bound{1, true}, {}}}}) {
    EXPECT_THROW(index.search(query, 0, 10), std::invalid_argument);
  }
}
