//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/schema/schema.h"

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// A schema: its fields' rules, and how one version follows another.

using fintan::analysis::EdgeNgrams;
using fintan::analysis::Stemming;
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

Field text(std::string name) { return field(std::move(name), FieldType::kText); }

Field keyword(std::string name, bool fold = false) {
  Field out = field(std::move(name), FieldType::kKeyword);
  out.fold_keyword = fold;
  return out;
}

}  // namespace

TEST(Schema, HoldsItsFieldsAtVersionOne) {
  Field body = text("body");
  body.stored = true;
  body.analyser.stemming = Stemming::kEnglish;
  const Schema schema({body, keyword("tag", true), field("size", FieldType::kNumber), field("sent", FieldType::kTime)});
  EXPECT_EQ(schema.version(), 1u);
  ASSERT_EQ(schema.fields().size(), 4u);
  ASSERT_NE(schema.find("body"), nullptr);
  EXPECT_EQ(*schema.find("body"), body);
  EXPECT_EQ(schema.find("sent")->type, FieldType::kTime);
  EXPECT_EQ(schema.find("missing"), nullptr);
  EXPECT_NO_THROW(Schema({}));
}

TEST(Schema, RefusesNamesNoFieldCanHave) {
  const std::string longest(fintan::schema::kMaxFieldName, 'n');
  EXPECT_NO_THROW(Schema({text(longest)}));
  EXPECT_NO_THROW(Schema({text("caf\xC3\xA9.title")}));
  for (const std::string& name : {std::string(), longest + "n", std::string("_id"), std::string("bad\xFF")})
    EXPECT_THROW(Schema({text(name)}), std::invalid_argument) << name;
}

TEST(Schema, RefusesARepeatedName) { EXPECT_THROW(Schema({text("a"), keyword("a")}), std::invalid_argument); }

TEST(Schema, RefusesMoreThanTheMostFields) {
  std::vector<Field> fields;
  for (std::size_t i = 0; i < fintan::schema::kMaxFields; ++i) fields.push_back(keyword("f" + std::to_string(i)));
  EXPECT_NO_THROW(Schema{fields});
  fields.push_back(keyword("one_more"));
  EXPECT_THROW(Schema{fields}, std::invalid_argument);
}

TEST(Schema, RefusesOptionsThatDoNotBelongToTheFieldsType) {
  Field grams = text("title");
  grams.analyser.edge_ngrams = EdgeNgrams{0, 3};
  EXPECT_THROW(Schema({grams}), std::invalid_argument);

  Field analysed_keyword = keyword("tag");
  analysed_keyword.analyser.stemming = Stemming::kEnglish;
  EXPECT_THROW(Schema({analysed_keyword}), std::invalid_argument);

  Field folded_number = field("size", FieldType::kNumber);
  folded_number.fold_keyword = true;
  EXPECT_THROW(Schema({folded_number}), std::invalid_argument);

  Field folded_text = text("body");
  folded_text.fold_keyword = true;
  EXPECT_THROW(Schema({folded_text}), std::invalid_argument);
}

TEST(Schema, AddingAFieldIsTheNextVersion) {
  const Schema first({text("body"), keyword("tag")});
  const auto second = first.evolve({keyword("tag"), text("subject"), text("body")});
  EXPECT_EQ(second.version(), 2u);
  ASSERT_EQ(second.fields().size(), 3u);
  EXPECT_EQ(second.fields()[0].name, "body");
  EXPECT_EQ(second.fields()[1].name, "tag");
  EXPECT_EQ(second.fields()[2].name, "subject");
  EXPECT_EQ(second.evolve({text("body"), keyword("tag"), text("subject"), keyword("folder")}).version(), 3u);
}

TEST(Schema, TheSameFieldsAreTheSameVersion) {
  const Schema first({text("body"), keyword("tag")});
  const auto same = first.evolve({keyword("tag"), text("body")});
  EXPECT_EQ(same.version(), 1u);
  EXPECT_EQ(same.fields(), first.fields());
}

TEST(Schema, AFieldIsNeverChangedOrRemoved) {
  const Schema first({text("body"), keyword("tag")});
  EXPECT_THROW(first.evolve({text("body")}), std::invalid_argument);
  EXPECT_THROW(first.evolve({text("body"), keyword("tag", true)}), std::invalid_argument);
  EXPECT_THROW(first.evolve({text("body"), text("tag")}), std::invalid_argument);
  Field stored = text("body");
  stored.stored = true;
  EXPECT_THROW(first.evolve({stored, keyword("tag")}), std::invalid_argument);
  EXPECT_THROW(first.evolve({text("body"), keyword("tag"), text("_new")}), std::invalid_argument);
}

TEST(Schema, AWildcardFieldIsStoredForItsCheck) {
  Field content = field("content", FieldType::kWildcard);
  EXPECT_THROW(Schema({content}), std::invalid_argument);
  content.stored = true;
  EXPECT_NO_THROW(Schema({content}));
  content.fold_keyword = true;
  EXPECT_THROW(Schema({content}), std::invalid_argument);
}
