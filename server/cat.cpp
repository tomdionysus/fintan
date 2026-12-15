//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/cat.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <numeric>
#include <stdexcept>

#include "server/access.h"

namespace fintan::server {

namespace {

namespace json = dannan::json;

constexpr std::string_view kUnits[] = {"b", "kb", "mb", "gb", "tb", "pb"};

std::vector<std::string> split(std::string_view text, char by) {
  std::vector<std::string> out;
  while (!text.empty()) {
    const auto end = text.find(by);
    if (end != 0) out.emplace_back(text.substr(0, end));
    text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
  }
  return out;
}

bool named(const CatColumn& column, std::string_view name) {
  return column.name == name || std::find(column.aliases.begin(), column.aliases.end(), name) != column.aliases.end();
}

// The columns to give, by their place in the table.
std::vector<std::size_t> chosen(const CatTable& table, const CatOptions& options) {
  std::vector<std::size_t> out;
  if (options.columns.empty()) {
    for (std::size_t at = 0; at < table.columns.size(); ++at)
      if (table.columns[at].shown) out.push_back(at);
    return out;
  }
  for (const auto& name : options.columns)
    for (std::size_t at = 0; at < table.columns.size(); ++at) {
      const auto wild = name.find('*') != std::string::npos;
      if (wild ? !matches_index(name, table.columns[at].name) : !named(table.columns[at], name)) continue;
      if (std::find(out.begin(), out.end(), at) == out.end()) out.push_back(at);
    }
  return out;
}

std::vector<std::size_t> sorted(const CatTable& table, const CatOptions& options) {
  std::vector<std::pair<std::size_t, bool>> keys;
  for (const auto& [name, descending] : options.sort) {
    const auto found = std::find_if(table.columns.begin(), table.columns.end(), [&](const CatColumn& column) { return named(column, name); });
    if (found == table.columns.end()) throw std::invalid_argument("Unable to sort by unknown sort key `" + name + "`");
    keys.emplace_back(static_cast<std::size_t>(found - table.columns.begin()), descending);
  }
  std::vector<std::size_t> rows(table.rows.size());
  std::iota(rows.begin(), rows.end(), std::size_t{0});
  std::stable_sort(rows.begin(), rows.end(), [&](std::size_t left, std::size_t right) {
    for (const auto& [column, descending] : keys) {
      const auto& a = table.rows[left][column];
      const auto& b = table.rows[right][column];
      if (a == b) continue;
      if (a.index() == 0 || b.index() == 0) return b.index() == 0;
      return descending ? b < a : a < b;
    }
    return false;
  });
  return rows;
}

// As Elasticsearch writes a size: the greatest unit it holds one of, with one decimal place, cut and not rounded.
std::string sized(std::uint64_t bytes) {
  std::size_t unit = 0;
  std::uint64_t one = 1;
  while (unit + 1 < std::size(kUnits) && bytes / one >= 1024) {
    one *= 1024;
    ++unit;
  }
  auto out = std::to_string(bytes / one);
  // The rest is under 2^50, so ten times it fits.
  if (const auto tenth = bytes % one * 10 / one; tenth != 0) out += "." + std::to_string(tenth);
  return out + std::string(kUnits[unit]);
}

// The bytes in the unit asked; none for the best one.
std::optional<std::uint64_t> unit_of(const std::string& name) {
  if (name.empty()) return std::nullopt;
  const auto found = std::find(std::begin(kUnits), std::end(kUnits), name);
  if (found == std::end(kUnits))
    throw std::invalid_argument("failed to parse [bytes] with value [" + name + "] as a size unit: unit is missing or unrecognized");
  return std::uint64_t{1} << (10 * (found - std::begin(kUnits)));
}

std::optional<std::string> written(const CatCell& cell, const CatColumn& column, std::optional<std::uint64_t> unit) {
  if (const auto* text = std::get_if<std::string>(&cell)) return *text;
  const auto* number = std::get_if<std::uint64_t>(&cell);
  if (number == nullptr) return std::nullopt;
  if (column.kind != CatColumn::Kind::bytes) return std::to_string(*number);
  return unit ? std::to_string(*number / *unit) : sized(*number);
}

// The characters a terminal shows, near enough: code points.
std::size_t width(std::string_view text) {
  return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xc0) != 0x80; }));
}

// The lines, their cells in columns; a last cell that stands to the left is not padded.
std::string aligned(const std::vector<std::vector<std::string>>& lines, const std::vector<bool>& right, std::string_view between) {
  std::vector<std::size_t> widths(right.size(), 0);
  for (const auto& line : lines)
    for (std::size_t at = 0; at < line.size(); ++at) widths[at] = std::max(widths[at], width(line[at]));
  std::string out;
  for (const auto& line : lines) {
    for (std::size_t at = 0; at < line.size(); ++at) {
      const std::string pad(widths[at] - width(line[at]), ' ');
      if (at != 0) out += between;
      if (right[at]) out += pad;
      out += line[at];
      if (!right[at] && at + 1 != line.size()) out += pad;
    }
    out += '\n';
  }
  return out;
}

}  // namespace

std::vector<std::string> cat_columns(std::string_view text) { return split(text, ','); }

std::vector<std::pair<std::string, bool>> cat_sort(std::string_view text) {
  std::vector<std::pair<std::string, bool>> out;
  for (const auto& key : split(text, ',')) {
    const auto colon = key.rfind(':');
    const auto order = colon == std::string::npos ? std::string("asc") : key.substr(colon + 1);
    if (order != "asc" && order != "desc") throw std::invalid_argument("[s] takes a column, then :asc or :desc, and not [" + key + "]");
    out.emplace_back(key.substr(0, colon), order == "desc");
  }
  return out;
}

std::string cat_text(const CatTable& table, const CatOptions& options) {
  const auto unit = unit_of(options.bytes);
  const auto columns = chosen(table, options);
  std::vector<bool> right;
  std::vector<std::vector<std::string>> lines;
  if (options.headings) lines.emplace_back();
  for (const auto at : columns) {
    right.push_back(table.columns[at].kind != CatColumn::Kind::text);
    if (options.headings) lines.front().push_back(table.columns[at].name);
  }
  for (const auto row : sorted(table, options)) {
    auto& line = lines.emplace_back();
    for (const auto at : columns) line.push_back(written(table.rows[row][at], table.columns[at], unit).value_or(""));
  }
  return columns.empty() ? std::string() : aligned(lines, right, " ");
}

json::array cat_json(const CatTable& table, const CatOptions& options) {
  const auto unit = unit_of(options.bytes);
  const auto columns = chosen(table, options);
  json::array out;
  for (const auto row : sorted(table, options)) {
    json::object entry;
    for (const auto at : columns) {
      const auto text = written(table.rows[row][at], table.columns[at], unit);
      entry[table.columns[at].name] = text ? json::value(*text) : json::value();
    }
    out.push_back(std::move(entry));
  }
  return out;
}

std::string cat_help(const CatTable& table) {
  std::vector<std::vector<std::string>> lines;
  for (const auto& column : table.columns) {
    std::string aliases;
    for (const auto& alias : column.aliases) aliases += (aliases.empty() ? "" : ",") + alias;
    lines.push_back({column.name, aliases, column.description});
  }
  return aligned(lines, {false, false, false}, " | ");
}

}  // namespace fintan::server
