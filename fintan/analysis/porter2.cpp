//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/analysis/porter2.h"

#include <cstddef>
#include <initializer_list>
#include <utility>

#include "fintan/unicode/utf8.h"

namespace fintan::analysis {
namespace {

// Follows Snowball's own definition, algorithms/english.sbl, routine for routine, on code points: a letter outside a
// to z is one character and a non-vowel, as Snowball counts it. 'Y' is a y that is a consonant, until the end.

using Text = std::u32string;
using View = std::u32string_view;

bool vowel(char32_t c) { return c == U'a' || c == U'e' || c == U'i' || c == U'o' || c == U'u' || c == U'y'; }

bool ends(const Text& w, std::size_t end, View suffix) { return end >= suffix.size() && View(w).substr(end - suffix.size(), suffix.size()) == suffix; }

bool ends(const Text& w, View suffix) { return ends(w, w.size(), suffix); }

bool has_vowel(const Text& w, std::size_t end) {
  for (std::size_t i = 0; i < end; ++i)
    if (vowel(w[i])) return true;
  return false;
}

// Snowball's "gopast v gopast non-v" from `from`: the position after the first non-vowel that follows a vowel.
std::size_t past_vowel_and_non_vowel(const Text& w, std::size_t from) {
  for (std::size_t i = from; i + 1 < w.size(); ++i)
    if (vowel(w[i]) && !vowel(w[i + 1])) return i + 2;
  return w.size();
}

// shortv, at `end`: a non-vowel other than w, x or Y after a vowel after a non-vowel; or a vowel then a non-vowel
// that are the whole word; or "past".
bool short_syllable(const Text& w, std::size_t end) {
  if (end >= 3) {
    const char32_t c = w[end - 1];
    if (!vowel(c) && c != U'w' && c != U'x' && c != U'Y' && vowel(w[end - 2]) && !vowel(w[end - 3])) return true;
  }
  return (end == 2 && vowel(w[0]) && !vowel(w[1])) || ends(w, end, U"past");
}

struct Rule {
  View suffix;
  View replacement;
};

// Snowball's "[substring] among (...)": the longest of the rules' suffixes that w ends in, or none.
const Rule* longest(const Text& w, std::initializer_list<Rule> rules) {
  const Rule* best = nullptr;
  for (const auto& rule : rules)
    if (ends(w, rule.suffix) && (!best || rule.suffix.size() > best->suffix.size())) best = &rule;
  return best;
}

void replace_end(Text& w, std::size_t length, View with) {
  w.resize(w.size() - length);
  w.append(with);
}

class Stemmer {
 public:
  explicit Stemmer(Text word) : _w(std::move(word)) {}

  Text run() {
    prelude();
    mark_regions();
    step_1a();
    step_1b();
    step_1c();
    step_2();
    step_3();
    step_4();
    step_5();
    for (auto& c : _w)
      if (c == U'Y') c = U'y';
    return std::move(_w);
  }

 private:
  void prelude() {
    if (!_w.empty() && _w[0] == U'\'') _w.erase(0, 1);
    for (std::size_t i = 0; i < _w.size(); ++i)
      if (_w[i] == U'y' && (i == 0 || vowel(_w[i - 1]))) _w[i] = U'Y';
  }

  void mark_regions() {
    _p1 = _w.size() + 1;
    for (const View prefix : {U"gener", U"commun", U"arsen", U"past", U"univers", U"later", U"emerg", U"organ", U"inter"})
      if (View(_w).substr(0, prefix.size()) == prefix) _p1 = prefix.size();
    if (_p1 > _w.size()) _p1 = past_vowel_and_non_vowel(_w, 0);
    _p2 = past_vowel_and_non_vowel(_w, _p1);
  }

  void step_1a() {
    if (const auto* rule = longest(_w, {{U"'", U""}, {U"'s", U""}, {U"'s'", U""}})) replace_end(_w, rule->suffix.size(), U"");
    const auto* rule = longest(_w, {{U"sses", U"ss"}, {U"ied", U""}, {U"ies", U""}, {U"s", U""}, {U"us", U""}, {U"ss", U""}});
    if (!rule) return;
    const auto before = _w.size() - rule->suffix.size();
    if (rule->suffix == U"sses") {
      replace_end(_w, 4, U"ss");
    } else if (rule->suffix == U"ied" || rule->suffix == U"ies") {
      replace_end(_w, 3, before >= 2 ? U"i" : U"ie");
    } else if (rule->suffix == U"s") {
      if (before >= 1 && has_vowel(_w, before - 1)) _w.pop_back();
    }
  }

  void step_1b() {
    const auto* rule = longest(_w, {{U"eed", U""}, {U"eedly", U""}, {U"ed", U""}, {U"edly", U""}, {U"ing", U""}, {U"ingly", U""}});
    if (!rule) return;
    const auto length = rule->suffix.size();
    const auto pos = _w.size() - length;
    const View stem = View(_w).substr(0, pos);
    if (rule->suffix.substr(0, 3) == U"eed") {
      if (pos >= _p1 && stem != U"proc" && stem != U"exc" && stem != U"succ") replace_end(_w, length, U"ee");
      return;
    }
    if (rule->suffix == U"ing") {
      if (stem.size() == 2 && stem[1] == U'y' && !vowel(stem[0])) {
        replace_end(_w, length + 1, U"ie");
        return;
      }
      for (const View word : {U"inn", U"out", U"cann", U"herr", U"earr", U"even"})
        if (stem == word) return;
    }
    if (!has_vowel(_w, pos)) return;
    _w.resize(pos);
    if (ends(_w, U"at") || ends(_w, U"bl") || ends(_w, U"iz")) {
      _w.push_back(U'e');
    } else if (double_ending()) {
      if (!(_w.size() == 3 && (_w[0] == U'a' || _w[0] == U'e' || _w[0] == U'o'))) _w.pop_back();
    } else if (_w.size() == _p1 && short_syllable(_w, _w.size())) {
      _w.push_back(U'e');
    }
  }

  bool double_ending() const {
    const auto n = _w.size();
    if (n < 2 || _w[n - 1] != _w[n - 2]) return false;
    return View(U"bdfgmnprt").find(_w[n - 1]) != View::npos;
  }

  void step_1c() {
    const auto n = _w.size();
    if (n >= 3 && (_w[n - 1] == U'y' || _w[n - 1] == U'Y') && !vowel(_w[n - 2])) _w[n - 1] = U'i';
  }

  void step_2() {
    const auto* rule = longest(
        _w, {{U"tional", U"tion"}, {U"enci", U"ence"},   {U"anci", U"ance"},   {U"abli", U"able"}, {U"entli", U"ent"},  {U"izer", U"ize"}, {U"ization", U"ize"},
             {U"ational", U"ate"}, {U"ation", U"ate"},   {U"ator", U"ate"},    {U"alism", U"al"},  {U"aliti", U"al"},   {U"alli", U"al"},  {U"fulness", U"ful"},
             {U"ousli", U"ous"},   {U"ousness", U"ous"}, {U"iveness", U"ive"}, {U"iviti", U"ive"}, {U"biliti", U"ble"}, {U"bli", U"ble"},  {U"ogist", U"og"},
             {U"ogi", U"og"},      {U"fulli", U"ful"},   {U"lessli", U"less"}, {U"li", U""}});
    if (!rule) return;
    const auto pos = _w.size() - rule->suffix.size();
    if (pos < _p1) return;
    if (rule->suffix == U"ogi" && (pos == 0 || _w[pos - 1] != U'l')) return;
    if (rule->suffix == U"li" && (pos == 0 || View(U"cdeghkmnrt").find(_w[pos - 1]) == View::npos)) return;
    replace_end(_w, rule->suffix.size(), rule->replacement);
  }

  void step_3() {
    const auto* rule = longest(_w, {{U"tional", U"tion"},
                                    {U"ational", U"ate"},
                                    {U"alize", U"al"},
                                    {U"icate", U"ic"},
                                    {U"iciti", U"ic"},
                                    {U"ical", U"ic"},
                                    {U"ful", U""},
                                    {U"ness", U""},
                                    {U"ative", U""}});
    if (!rule) return;
    const auto pos = _w.size() - rule->suffix.size();
    if (pos < _p1 || (rule->suffix == U"ative" && pos < _p2)) return;
    replace_end(_w, rule->suffix.size(), rule->replacement);
  }

  void step_4() {
    const auto* rule = longest(_w, {{U"al", U""},
                                    {U"ance", U""},
                                    {U"ence", U""},
                                    {U"er", U""},
                                    {U"ic", U""},
                                    {U"able", U""},
                                    {U"ible", U""},
                                    {U"ant", U""},
                                    {U"ement", U""},
                                    {U"ment", U""},
                                    {U"ent", U""},
                                    {U"ism", U""},
                                    {U"ate", U""},
                                    {U"iti", U""},
                                    {U"ous", U""},
                                    {U"ive", U""},
                                    {U"ize", U""},
                                    {U"ion", U""}});
    if (!rule) return;
    const auto pos = _w.size() - rule->suffix.size();
    if (pos < _p2) return;
    if (rule->suffix == U"ion" && (pos == 0 || (_w[pos - 1] != U's' && _w[pos - 1] != U't'))) return;
    replace_end(_w, rule->suffix.size(), U"");
  }

  void step_5() {
    const auto n = _w.size();
    if (ends(_w, U"e")) {
      if (n - 1 >= _p2 || (n - 1 >= _p1 && !short_syllable(_w, n - 1))) _w.pop_back();
    } else if (ends(_w, U"ll") && n - 1 >= _p2) {
      _w.pop_back();
    }
  }

  Text _w;
  std::size_t _p1 = 0;
  std::size_t _p2 = 0;
};

}  // namespace

std::string stem_english(std::string_view word) {
  static constexpr std::pair<std::string_view, std::string_view> kExceptions[] = {
      {"skis", "ski"},    {"skies", "sky"},   {"idly", "idl"},      {"gently", "gentl"}, {"ugly", "ugli"},
      {"early", "earli"}, {"only", "onli"},   {"singly", "singl"},  {"sky", "sky"},      {"news", "news"},
      {"howe", "howe"},   {"atlas", "atlas"}, {"cosmos", "cosmos"}, {"bias", "bias"},    {"andes", "andes"}};
  for (const auto& [form, stem] : kExceptions)
    if (word == form) return std::string(stem);
  auto text = unicode::decode_utf8(word);
  if (text.size() < 3) return std::string(word);
  return unicode::encode_utf8(Stemmer(std::move(text)).run());
}

}  // namespace fintan::analysis
