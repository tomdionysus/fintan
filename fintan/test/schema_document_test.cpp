//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include "fintan/schema/document.h"

// A document against its schema: what can be indexed and what is refused.

using fintan::schema::Document;
using fintan::schema::Field;
using fintan::schema::FieldType;
using fintan::schema::Schema;
using fintan::schema::Time;
using fintan::schema::validate;

namespace {

Field field(std::string name, FieldType type) {
  Field out;
  out.name = std::move(name);
  out.type = type;
  return out;
}

Schema mail_schema() {
  Field folder = field("folder", FieldType::kKeyword);
  folder.fold_keyword = true;
  return Schema({field("body", FieldType::kText), folder, field("size", FieldType::kNumber), field("sent", FieldType::kTime)});
}

Document mail() {
  return Document{"msg-1", 7, {{"body", std::string("Hello")}, {"folder", std::string("INBOX")}, {"size", 1024.0}, {"sent", Time{1765670400000}}}};
}

}  // namespace

TEST(Document, AWellFormedDocumentIsAccepted) {
  EXPECT_NO_THROW(validate(mail(), mail_schema()));
  // Fields may be absent, or given more than once for several values; an id is any bytes.
  EXPECT_NO_THROW(validate(Document{std::string("\0\xFF", 2), 0, {}}, mail_schema()));
  EXPECT_NO_THROW(validate(Document{"m", 1, {{"folder", std::string("a")}, {"folder", std::string("b")}}}, mail_schema()));
}

TEST(Document, TheIdMustBeOneToTheMostBytes) {
  auto document = mail();
  document.id = std::string(fintan::schema::kMaxDocumentId, 'i');
  EXPECT_NO_THROW(validate(document, mail_schema()));
  document.id.push_back('i');
  EXPECT_THROW(validate(document, mail_schema()), std::invalid_argument);
  document.id.clear();
  EXPECT_THROW(validate(document, mail_schema()), std::invalid_argument);
}

TEST(Document, AFieldTheSchemaLacksIsRefused) {
  auto document = mail();
  document.values.emplace_back("cc", std::string("someone"));
  EXPECT_THROW(validate(document, mail_schema()), std::invalid_argument);
}

TEST(Document, AValueMustBeOfItsFieldsKind) {
  for (const auto& [field, value] :
       std::vector<std::pair<std::string, fintan::schema::Value>>{{"body", 1.0}, {"folder", Time{1}}, {"size", std::string("big")}, {"sent", 1.0}}) {
    EXPECT_THROW(validate(Document{"m", 1, {{field, value}}}, mail_schema()), std::invalid_argument) << field;
  }
}

TEST(Document, ANumberMustBeFinite) {
  for (const double number : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()})
    EXPECT_THROW(validate(Document{"m", 1, {{"size", number}}}, mail_schema()), std::invalid_argument);
}

// A keyword is one term of at most kMaxTermBytes, 32,766, Lucene's bound; past it the document is refused as holding an
// immense term.
TEST(Document, AKeywordsTermMustFitTheTermBound) {
  EXPECT_EQ(fintan::analysis::kMaxTermBytes, 32766u);
  const std::string longest(fintan::analysis::kMaxTermBytes, 'k');
  EXPECT_NO_THROW(validate(Document{"m", 1, {{"folder", longest}}}, mail_schema()));
  EXPECT_THROW(validate(Document{"m", 1, {{"folder", longest + "k"}}}, mail_schema()), fintan::analysis::ImmenseTerm);
  // The bound is on the folded term: U+0149 is 2 bytes and folds to 3 (U+02BC, n), so 11,000 of them are 22,000 bytes
  // that fold to 33,000.
  std::string apostrophe_n;
  for (int i = 0; i < 11000; ++i) apostrophe_n += "\xC5\x89";
  EXPECT_THROW(validate(Document{"m", 1, {{"folder", apostrophe_n}}}, mail_schema()), fintan::analysis::ImmenseTerm);
}

// A text value is cut into pieces of its analyser's max_token_length; one whose folded piece would pass the term bound
// is refused here, before it is stored, not when it is indexed.
TEST(Document, ATextsPiecesMustFitTheTermBound) {
  const std::string word(40000, 'a');
  EXPECT_NO_THROW(validate(Document{"m", 1, {{"body", "x " + word}}}, mail_schema()));  // cut into pieces of 255
  Field body = field("body", FieldType::kText);
  body.analyser.max_token_length = fintan::analysis::kMaxTokenLength;
  const Schema wide({body});
  EXPECT_NO_THROW(validate(Document{"m", 1, {{"body", std::string(fintan::analysis::kMaxTermBytes, 'a')}}}, wide));
  EXPECT_THROW(validate(Document{"m", 1, {{"body", "x " + word}}}, wide), fintan::analysis::ImmenseTerm);
}

TEST(Document, AWildcardValueIsAStringOfAnyLength) {
  Field content = field("content", FieldType::kWildcard);
  content.stored = true;
  const Schema schema({content});
  EXPECT_NO_THROW(validate(Document{"a", 1, {{"content", std::string(100000, 'x')}}}, schema));
  EXPECT_THROW(validate(Document{"a", 1, {{"content", 3.0}}}, schema), std::invalid_argument);
}
