//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace fintan::query {

// One term of a text or keyword field, not analysed; a keyword field that folds folds it, as the value was. A field
// the schema lacks matches nothing.
struct Term {
  std::string field;
  std::string value;
};

// Text analysed by the field's own analyser (a keyword field's: the whole text, one term); a document matches with any
// of the terms, scored by the sum of their scores.
struct Match {
  std::string field;
  std::string text;
};

struct Query;

// Every must clause matches, at least minimum_should_match of the should clauses (by default 1 if there is no must
// clause and some should clause, else 0), and no must_not clause. The score is the sum of the matching must and should
// clauses' scores; a bool with neither matches every document it does not exclude, scoring 0.
struct Bool {
  std::vector<Query> must;
  std::vector<Query> should;
  std::vector<Query> must_not;
  std::optional<std::size_t> minimum_should_match;
};

struct Query {
  std::variant<Term, Match, Bool> node;
};

}  // namespace fintan::query
