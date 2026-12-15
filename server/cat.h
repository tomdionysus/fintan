//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "dannan/json/json.h"

// The tables the _cat endpoints answer with, rendered as Elasticsearch renders its own. Pure: the API makes each table.

namespace fintan::server {

// A blank, text, or a number, which a column of bytes writes in the unit asked.
using CatCell = std::variant<std::monostate, std::string, std::uint64_t>;

struct CatColumn {
  enum class Kind { text, number, bytes };  // numbers and bytes stand to the right

  std::string name;
  std::vector<std::string> aliases;
  std::string description;
  Kind kind = Kind::text;
  bool shown = true;  // when h names no columns
};

struct CatTable {
  std::vector<CatColumn> columns;
  std::vector<std::vector<CatCell>> rows;  // each as long as the columns
};

struct CatOptions {
  bool headings = false;                           // v
  std::vector<std::string> columns;                // h: names, aliases and patterns, in the order to give them; none for those shown
  std::vector<std::pair<std::string, bool>> sort;  // s: a name or alias, and whether the greatest comes first
  std::string bytes;                               // b, kb, mb, gb, tb or pb: whole units with no suffix; empty for the best unit with one
};

// h's value, columns with commas between them.
std::vector<std::string> cat_columns(std::string_view text);
// s's value, columns with commas between them, each ending ":asc", ":desc" or neither. Throws std::invalid_argument for
// another ending.
std::vector<std::pair<std::string, bool>> cat_sort(std::string_view text);

// Both put blanks last and leave out a column the table lacks, and throw std::invalid_argument for a sort by one and for
// a unit of bytes there is not. As lines of text in columns, each line ended; empty for no rows and no headings:
std::string cat_text(const CatTable& table, const CatOptions& options);
// As an array of objects, each value a string, or null for a blank:
dannan::json::array cat_json(const CatTable& table, const CatOptions& options);
// Every column's name, aliases and description, a line each.
std::string cat_help(const CatTable& table);

}  // namespace fintan::server
