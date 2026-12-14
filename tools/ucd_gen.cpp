//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// ucd_gen: writes the Unicode tables of fintan/unicode/ucd.cpp from the UCD data files kept in fintan/unicode/data/.
// A build tool and its own composition root, run by fintan/CMakeLists.txt: ucd_gen <data directory> <output file>.
// Fails on anything in the files it does not understand, rather than writing a table that is quietly wrong.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using Cp = std::uint32_t;
constexpr Cp kCodePoints = 0x110000;

// Hangul syllables, by the algorithm of Unicode chapter 3.12.
constexpr Cp kSBase = 0xAC00, kLBase = 0x1100, kVBase = 0x1161, kTBase = 0x11A7;
constexpr Cp kVCount = 21, kTCount = 28, kNCount = kVCount * kTCount, kSCount = 19 * kNCount;

std::string trim(const std::string& s) {
  const auto first = s.find_first_not_of(" \t\r");
  if (first == std::string::npos) return "";
  return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}

Cp hex(const std::string& token) {
  std::size_t used = 0;
  const auto value = std::stoul(token, &used, 16);
  if (used != token.size() || value >= kCodePoints) throw std::runtime_error("not a code point: '" + token + "'");
  return static_cast<Cp>(value);
}

std::vector<Cp> sequence(const std::string& field) {
  std::istringstream in(field);
  std::vector<Cp> out;
  std::string token;
  while (in >> token) out.push_back(hex(token));
  return out;
}

std::pair<Cp, Cp> range(const std::string& field) {
  const auto dots = field.find("..");
  if (dots == std::string::npos) return {hex(field), hex(field)};
  return {hex(field.substr(0, dots)), hex(field.substr(dots + 2))};
}

// Each data line of a UCD file, its comment removed and its fields split on ';' and trimmed.
void each_line(const std::string& path, const std::function<void(const std::vector<std::string>&)>& handle) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot read " + path);
  std::string line;
  while (std::getline(in, line)) {
    line = line.substr(0, line.find('#'));
    if (trim(line).empty()) continue;
    std::vector<std::string> fields;
    std::istringstream split(line);
    std::string field;
    while (std::getline(split, field, ';')) fields.push_back(trim(field));
    if (line.back() == ';') fields.emplace_back();
    handle(fields);
  }
}

// The Unicode version, from the first line of a file: "# DerivedNormalizationProps-17.0.0.txt".
std::string version_of(const std::string& path) {
  std::ifstream in(path);
  std::string first;
  std::getline(in, first);
  const auto dash = first.rfind('-');
  const auto dot = first.rfind(".txt");
  if (dash == std::string::npos || dot == std::string::npos || dot < dash) throw std::runtime_error("no version in " + path);
  return first.substr(dash + 1, dot - dash - 1);
}

const std::vector<std::string> kWordBreakNames = {
    "Other",        "CR",           "LF",        "Newline",   "Extend", "ZWJ",     "Regional_Indicator", "Format",   "Katakana", "Hebrew_Letter", "ALetter",
    "Single_Quote", "Double_Quote", "MidNumLet", "MidLetter", "MidNum", "Numeric", "ExtendNumLet",       "WSegSpace"};

struct Database {
  std::string version;
  std::vector<std::uint8_t> word_break = std::vector<std::uint8_t>(kCodePoints, 0);
  std::vector<bool> pictographic = std::vector<bool>(kCodePoints, false);
  std::vector<bool> letter_or_number = std::vector<bool>(kCodePoints, false);
  std::vector<std::uint8_t> combining = std::vector<std::uint8_t>(kCodePoints, 0);
  std::map<Cp, std::pair<bool, std::vector<Cp>>> decomposition;  // one level, true when compatibility
  std::vector<bool> composition_excluded = std::vector<bool>(kCodePoints, false);
  struct Fold {
    Cp lo, hi;
    std::vector<Cp> to;
  };
  std::vector<Fold> fold;
};

Database read(const std::string& dir) {
  Database db;
  db.version = version_of(dir + "/DerivedNormalizationProps.txt");

  Cp first_of_range = 0;
  each_line(dir + "/UnicodeData.txt", [&](const std::vector<std::string>& f) {
    if (f.size() < 6) throw std::runtime_error("UnicodeData.txt: short line");
    const Cp c = hex(f[0]);
    const auto& name = f[1];
    const bool letter_or_number = !f[2].empty() && (f[2][0] == 'L' || f[2][0] == 'N');
    const auto ccc = static_cast<std::uint8_t>(std::stoul(f[3]));
    // A range is two lines, "<CJK Ideograph, First>" and "<CJK Ideograph, Last>", with the same properties.
    const auto ends_with = [&](const std::string& tail) {
      return name.size() >= tail.size() && name.compare(name.size() - tail.size(), tail.size(), tail) == 0;
    };
    Cp lo = c;
    if (ends_with(", First>")) {
      first_of_range = c;
      return;
    }
    if (ends_with(", Last>")) {
      if (first_of_range == 0) throw std::runtime_error("UnicodeData.txt: a range's Last without its First");
      lo = first_of_range;
      first_of_range = 0;
    }
    for (Cp x = lo; x <= c; ++x) {
      db.letter_or_number[x] = letter_or_number;
      db.combining[x] = ccc;
    }
    if (!f[5].empty()) {
      const bool compat = f[5][0] == '<';
      db.decomposition[c] = {compat, sequence(compat ? f[5].substr(f[5].find('>') + 1) : f[5])};
    }
  });

  each_line(dir + "/WordBreakProperty.txt", [&](const std::vector<std::string>& f) {
    const auto at = std::find(kWordBreakNames.begin(), kWordBreakNames.end(), f.at(1));
    if (at == kWordBreakNames.end()) throw std::runtime_error("WordBreakProperty.txt: unknown value " + f.at(1));
    const auto [lo, hi] = range(f[0]);
    for (Cp x = lo; x <= hi; ++x) db.word_break[x] = static_cast<std::uint8_t>(at - kWordBreakNames.begin());
  });

  each_line(dir + "/emoji-data.txt", [&](const std::vector<std::string>& f) {
    if (f.at(1) != "Extended_Pictographic") return;
    const auto [lo, hi] = range(f[0]);
    for (Cp x = lo; x <= hi; ++x) db.pictographic[x] = true;
  });

  each_line(dir + "/DerivedNormalizationProps.txt", [&](const std::vector<std::string>& f) {
    if (f.at(1) == "Full_Composition_Exclusion") {
      const auto [lo, hi] = range(f[0]);
      for (Cp x = lo; x <= hi; ++x) db.composition_excluded[x] = true;
    } else if (f[1] == "NFKC_CF") {
      const auto [lo, hi] = range(f[0]);
      db.fold.push_back({lo, hi, sequence(f.at(2))});
    }
  });
  if (db.fold.size() < 1000) throw std::runtime_error("DerivedNormalizationProps.txt: too few NFKC_CF mappings");
  return db;
}

bool hangul_syllable(Cp c) { return c >= kSBase && c < kSBase + kSCount; }

// The full decomposition of c, canonical only or compatibility too, applied until nothing changes.
void decompose(const Database& db, Cp c, bool compat, std::vector<Cp>& out) {
  if (hangul_syllable(c)) {
    const Cp s = c - kSBase;
    out.push_back(kLBase + s / kNCount);
    out.push_back(kVBase + (s % kNCount) / kTCount);
    if (s % kTCount != 0) out.push_back(kTBase + s % kTCount);
    return;
  }
  const auto found = db.decomposition.find(c);
  if (found == db.decomposition.end() || (found->second.first && !compat)) {
    out.push_back(c);
    return;
  }
  for (const Cp part : found->second.second) decompose(db, part, compat, out);
}

class Writer {
 public:
  explicit Writer(std::ostream& out) : _out(out) {}

  // Runs of equal non-default values, as {lo, hi, value}.
  template <class Value>
  void ranges(const std::string& type, const std::string& name, const std::function<Value(Cp)>& value, const std::function<std::string(Value)>& spell) {
    _out << "const " << type << " " << name << "[] = {\n";
    std::size_t count = 0;
    for (Cp c = 0; c < kCodePoints;) {
      const Value v = value(c);
      Cp end = c + 1;
      while (end < kCodePoints && value(end) == v) ++end;
      if (v != Value{}) {
        _out << "    {0x" << std::hex << c << ", 0x" << end - 1 << std::dec;
        const auto spelled = spell(v);
        if (!spelled.empty()) _out << ", " << spelled;
        _out << "},\n";
        ++count;
      }
      c = end;
    }
    _out << "};\n\n";
    std::cerr << "ucd_gen: " << name << ": " << count << " ranges\n";
  }

  // Code points in the shared pool, returning their offset; a sequence already there is shared.
  std::uint32_t pooled(const std::vector<Cp>& seq) {
    const auto found = _pooled.find(seq);
    if (found != _pooled.end()) return found->second;
    const auto offset = static_cast<std::uint32_t>(_pool.size());
    _pool.insert(_pool.end(), seq.begin(), seq.end());
    _pooled[seq] = offset;
    return offset;
  }

  void pool() {
    _out << "const char32_t kPool[] = {";
    for (std::size_t i = 0; i < _pool.size(); ++i) _out << (i % 12 == 0 ? "\n    " : " ") << "0x" << std::hex << _pool[i] << std::dec << ",";
    _out << "\n};\n\n";
    std::cerr << "ucd_gen: kPool: " << _pool.size() << " code points\n";
  }

  std::ostream& out() { return _out; }

 private:
  std::ostream& _out;
  std::vector<Cp> _pool;
  std::map<std::vector<Cp>, std::uint32_t> _pooled;
};

void write(const Database& db, std::ostream& stream) {
  Writer w(stream);
  auto& out = w.out();
  out << "// Generated by tools/ucd_gen.cpp from fintan/unicode/data/ (Unicode " << db.version << "). Do not edit.\n\n";
  out << "constexpr char kUcdVersion[] = \"" << db.version << "\";\n\n";

  w.ranges<std::uint8_t>(
      "WordBreakRange", "kWordBreak", [&](Cp c) { return db.word_break[c]; }, [](std::uint8_t v) { return "WordBreak::" + kWordBreakNames[v]; });
  w.ranges<bool>("Range", "kPictographic", [&](Cp c) { return static_cast<bool>(db.pictographic[c]); }, [](bool) { return std::string(); });
  w.ranges<bool>("Range", "kLetterOrNumber", [&](Cp c) { return static_cast<bool>(db.letter_or_number[c]); }, [](bool) { return std::string(); });
  w.ranges<std::uint8_t>("ClassRange", "kCombiningClass", [&](Cp c) { return db.combining[c]; }, [](std::uint8_t v) { return std::to_string(v); });

  // Decompositions, fully applied, of every code point that has one; Hangul syllables are left to the algorithm.
  std::vector<std::pair<Cp, std::uint32_t>> canonical, compatibility;
  std::vector<std::size_t> canonical_length, compatibility_length;
  for (const auto& [c, entry] : db.decomposition) {
    std::vector<Cp> full;
    decompose(db, c, true, full);
    compatibility.emplace_back(c, w.pooled(full));
    compatibility_length.push_back(full.size());
    if (entry.first) continue;
    full.clear();
    decompose(db, c, false, full);
    canonical.emplace_back(c, w.pooled(full));
    canonical_length.push_back(full.size());
  }
  const auto mappings = [&](const char* name, const std::vector<std::pair<Cp, std::uint32_t>>& entries, const std::vector<std::size_t>& lengths) {
    out << "const Mapping " << name << "[] = {\n";
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (lengths[i] > 255) throw std::runtime_error("a decomposition longer than 255");
      out << "    {0x" << std::hex << entries[i].first << std::dec << ", " << entries[i].second << ", " << lengths[i] << "},\n";
    }
    out << "};\n\n";
    std::cerr << "ucd_gen: " << name << ": " << entries.size() << " mappings\n";
  };
  mappings("kCanonical", canonical, canonical_length);
  mappings("kCompatibility", compatibility, compatibility_length);

  // Primary composites: canonical decompositions of two, not excluded from composition.
  std::vector<std::tuple<Cp, Cp, Cp>> pairs;
  for (const auto& [c, entry] : db.decomposition) {
    if (entry.first || db.composition_excluded[c]) continue;
    if (entry.second.size() != 2) throw std::runtime_error("a primary composite whose decomposition is not two code points");
    pairs.emplace_back(entry.second[0], entry.second[1], c);
  }
  std::sort(pairs.begin(), pairs.end());
  out << "const Composition kCompositions[] = {\n";
  for (const auto& [first, second, composite] : pairs) out << "    {0x" << std::hex << first << ", 0x" << second << ", 0x" << composite << std::dec << "},\n";
  out << "};\n\n";
  std::cerr << "ucd_gen: kCompositions: " << pairs.size() << " pairs\n";

  // NFKC_Casefold, as the file gives it: ranges that map each of their code points to the same sequence.
  auto fold = db.fold;
  std::sort(fold.begin(), fold.end(), [](const Database::Fold& a, const Database::Fold& b) { return a.lo < b.lo; });
  out << "const RangeMapping kCaseFold[] = {\n";
  for (std::size_t i = 0; i < fold.size(); ++i) {
    if (i > 0 && fold[i].lo <= fold[i - 1].hi) throw std::runtime_error("NFKC_CF ranges overlap");
    if (fold[i].to.size() > 255) throw std::runtime_error("an NFKC_CF mapping longer than 255");
    out << "    {0x" << std::hex << fold[i].lo << ", 0x" << fold[i].hi << std::dec << ", " << w.pooled(fold[i].to) << ", " << fold[i].to.size() << "},\n";
  }
  out << "};\n\n";
  std::cerr << "ucd_gen: kCaseFold: " << fold.size() << " ranges\n";

  w.pool();
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: ucd_gen <data directory> <output file>\n";
    return 2;
  }
  try {
    const auto db = read(argv[1]);
    std::ostringstream text;
    write(db, text);
    const std::string temporary = std::string(argv[2]) + ".tmp";
    {
      std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
      out << text.str();
      if (!out.flush()) throw std::runtime_error("cannot write " + temporary);
    }
    if (std::rename(temporary.c_str(), argv[2]) != 0) throw std::runtime_error(std::string("cannot rename onto ") + argv[2]);
  } catch (const std::exception& e) {
    std::cerr << "ucd_gen: " << e.what() << "\n";
    return 1;
  }
  return 0;
}
