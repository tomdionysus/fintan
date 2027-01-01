//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/query/term_match.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>

#include "fintan/unicode/utf8.h"

namespace fintan::query {
namespace {

void check_pattern_length(std::string_view pattern) {
  if (pattern.size() > kMaxPatternBytes)
    throw std::invalid_argument("pattern is " + std::to_string(pattern.size()) + " bytes, past " + std::to_string(kMaxPatternBytes));
}

char32_t fold_code_point(char32_t c) { return c >= U'A' && c <= U'Z' ? c - U'A' + U'a' : c; }

char fold_byte(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

// Whether the bytes held are the run, whose letters are lower case, in either case.
bool same_folded(std::string_view held, std::string_view run) {
  return held.size() == run.size() && std::equal(held.begin(), held.end(), run.begin(), [](char h, char r) { return fold_byte(h) == r; });
}

// Where the run, whose letters are lower case, first stands in the bytes at or after `from`, in either case; npos when
// nowhere. The search is for the run's first byte in each case, so most of the bytes are passed over unread.
std::size_t find_folded(std::string_view bytes, std::string_view run, std::size_t from) {
  if (run.size() > bytes.size()) return std::string_view::npos;
  const std::size_t last = bytes.size() - run.size();
  const char lower = run.front();
  const bool letter = lower >= 'a' && lower <= 'z';
  std::size_t a = bytes.find(lower, from);
  std::size_t b = letter ? bytes.find(static_cast<char>(lower - 'a' + 'A'), from) : std::string_view::npos;
  for (;;) {
    const std::size_t at = std::min(a, b);
    if (at > last) return std::string_view::npos;
    if (same_folded(bytes.substr(at + 1, run.size() - 1), run.substr(1))) return at;
    if (at == a) {
      a = bytes.find(lower, at + 1);
    } else {
      b = bytes.find(static_cast<char>(lower - 'a' + 'A'), at + 1);
    }
  }
}

char32_t other_case(char32_t c) {
  if (c >= U'A' && c <= U'Z') return c - U'A' + U'a';
  if (c >= U'a' && c <= U'z') return c - U'a' + U'A';
  return c;
}

// What a part of a regexp tells of the values it matches, after Russ Cox: whether it matches the empty string; its exact
// strings (folded bytes) when they are few; otherwise prefixes and suffixes its matches start and end with; and a plan
// its matches satisfy.
struct Info {
  bool empty = false;
  std::optional<std::set<std::string>> exact;
  std::set<std::string> prefix;
  std::set<std::string> suffix;
  TrigramQuery match;
};

constexpr std::size_t kMaxExact = 16;
constexpr std::size_t kMaxAffixes = 32;

Info anything(bool empty) { return Info{.empty = empty, .exact = std::nullopt, .prefix = {""}, .suffix = {""}, .match = {}}; }

// The plan that a value contains one of these strings: all when one of them is under three bytes.
TrigramQuery any_of(const std::set<std::string>& strings) {
  if (strings.empty()) return {};
  std::optional<TrigramQuery> out;
  for (const auto& s : strings) {
    if (s.size() < 3) return {};
    out = out ? either(std::move(*out), contains(s)) : contains(s);
  }
  return *out;
}

std::set<std::string> cross(const std::set<std::string>& a, const std::set<std::string>& b) {
  std::set<std::string> out;
  for (const auto& x : a)
    for (const auto& y : b) out.insert(x + y);
  return out;
}

const std::set<std::string>& prefixes(const Info& info) { return info.exact ? *info.exact : info.prefix; }
const std::set<std::string>& suffixes(const Info& info) { return info.exact ? *info.exact : info.suffix; }

// Bounds the affix sets: past kMaxAffixes the plan first takes what they say, then each is cut shorter (a prefix of a
// prefix is still one), down to the empty string.
void bound(Info& info) {
  for (const bool front : {true, false}) {
    auto& set = front ? info.prefix : info.suffix;
    if (set.size() <= kMaxAffixes) continue;
    info.match = both(std::move(info.match), any_of(set));
    for (std::size_t keep = 2; set.size() > kMaxAffixes; --keep) {
      std::set<std::string> cut;
      for (const auto& s : set) cut.insert(s.size() <= keep ? s : front ? s.substr(0, keep) : s.substr(s.size() - keep));
      set = std::move(cut);
      if (keep == 0) break;
    }
  }
}

// The exact strings given up: they become the affixes, and the plan takes them.
void inexact(Info& info) {
  if (!info.exact) return;
  info.match = both(std::move(info.match), any_of(*info.exact));
  info.prefix = *info.exact;
  info.suffix = *info.exact;
  info.exact.reset();
  bound(info);
}

Info concat(Info x, Info y) {
  Info z;
  z.empty = x.empty && y.empty;
  z.match = both(x.match, y.match);
  z.match = both(std::move(z.match), any_of(cross(suffixes(x), prefixes(y))));
  if (x.exact && y.exact && x.exact->size() * y.exact->size() <= kMaxExact) {
    z.exact = cross(*x.exact, *y.exact);
    return z;
  }
  if (x.exact) {
    z.prefix = cross(*x.exact, prefixes(y));
  } else {
    z.prefix = x.prefix;
    if (x.empty) z.prefix.insert(prefixes(y).begin(), prefixes(y).end());
  }
  if (y.exact) {
    z.suffix = cross(suffixes(x), *y.exact);
  } else {
    z.suffix = y.suffix;
    if (y.empty) z.suffix.insert(suffixes(x).begin(), suffixes(x).end());
  }
  if (x.exact) z.match = both(std::move(z.match), any_of(*x.exact));
  if (y.exact) z.match = both(std::move(z.match), any_of(*y.exact));
  bound(z);
  return z;
}

Info alternate(Info x, Info y) {
  Info z;
  z.empty = x.empty || y.empty;
  if (x.exact && y.exact) {
    std::set<std::string> all = *x.exact;
    all.insert(y.exact->begin(), y.exact->end());
    if (all.size() <= kMaxExact) {
      z.exact = std::move(all);
      z.match = either(x.match, y.match);
      return z;
    }
  }
  inexact(x);
  inexact(y);
  z.prefix = x.prefix;
  z.prefix.insert(y.prefix.begin(), y.prefix.end());
  z.suffix = x.suffix;
  z.suffix.insert(y.suffix.begin(), y.suffix.end());
  z.match = either(std::move(x.match), std::move(y.match));
  bound(z);
  return z;
}

}  // namespace

bool wildcard_matches(std::string_view pattern, std::string_view term, bool case_insensitive) {
  return WildcardPattern(pattern, case_insensitive).matches(term);
}

WildcardPattern::WildcardPattern(std::string_view pattern, bool case_insensitive) : _fold(case_insensitive) {
  check_pattern_length(pattern);
  _runs.emplace_back();
  for (std::size_t i = 0; i < pattern.size() && _plain; ++i) {
    char c = pattern[i];
    if (c == '*') {
      _runs.emplace_back();
      continue;
    }
    if (c == '\\' && i + 1 < pattern.size()) {
      c = pattern[++i];
    } else if (c == '?') {
      _plain = false;
    }
    if (static_cast<unsigned char>(c) >= 0x80) _plain = false;
    _runs.back() += _fold ? fold_byte(c) : c;
  }
  if (_plain) return;
  _runs.clear();
  const std::u32string decoded = unicode::decode_utf8(pattern);
  for (std::size_t i = 0; i < decoded.size(); ++i) {
    if (decoded[i] == U'\\' && i + 1 < decoded.size()) {
      _units.push_back({decoded[++i], true});
    } else {
      _units.push_back({decoded[i], decoded[i] != U'*' && decoded[i] != U'?'});
    }
  }
  if (_fold)
    for (auto& unit : _units) unit.code_point = fold_code_point(unit.code_point);
}

bool WildcardPattern::plain_matches(std::string_view term) const {
  const auto same = [&](std::string_view held, std::string_view run) { return _fold ? same_folded(held, run) : held == run; };
  const std::string& first = _runs.front();
  if (_runs.size() == 1) return term.size() == first.size() && same(term, first);
  const std::string& last = _runs.back();
  // The two ends are apart: `a*a` is not `a`.
  if (term.size() < first.size() + last.size()) return false;
  if (!same(term.substr(0, first.size()), first) || !same(term.substr(term.size() - last.size()), last)) return false;
  // Each run between, at its leftmost place after the one before: what a star gives up early it can never need later.
  const std::string_view middle = term.substr(first.size(), term.size() - first.size() - last.size());
  std::size_t at = 0;
  for (std::size_t r = 1; r + 1 < _runs.size(); ++r) {
    const std::string& run = _runs[r];
    if (run.empty()) continue;
    const std::size_t found = _fold ? find_folded(middle, run, at) : middle.find(run, at);
    if (found == std::string_view::npos) return false;
    at = found + run.size();
  }
  return true;
}

bool WildcardPattern::matches(std::string_view term_bytes) const {
  if (_plain) return plain_matches(term_bytes);
  std::u32string term = unicode::decode_utf8(term_bytes);
  if (_fold)
    for (auto& c : term) c = fold_code_point(c);
  // matched[j]: the pattern's first j units match the term's first i code points, row by row over i.
  std::vector<char> matched(_units.size() + 1, 0), next(_units.size() + 1, 0);
  matched[0] = 1;
  for (std::size_t j = 0; j < _units.size() && !_units[j].literal && _units[j].code_point == U'*'; ++j) matched[j + 1] = 1;
  for (const char32_t c : term) {
    std::fill(next.begin(), next.end(), 0);
    for (std::size_t j = 0; j < _units.size(); ++j) {
      const Unit& unit = _units[j];
      if (!unit.literal && unit.code_point == U'*') {
        next[j + 1] = static_cast<char>(next[j] || matched[j + 1] || matched[j]);
      } else if (matched[j] && (!unit.literal || unit.code_point == c)) {
        next[j + 1] = 1;
      }
    }
    std::swap(matched, next);
  }
  return matched[_units.size()] != 0;
}

// Parses a pattern to a tree, then builds the automaton from it back to front: each node is built given the state it
// continues to, so a repetition builds its body afresh for each copy.
class RegexpCompiler {
 public:
  RegexpCompiler(CompiledRegexp& out, std::string_view pattern, bool case_insensitive)
      : _out(out), _pattern(unicode::decode_utf8(pattern)), _case_insensitive(case_insensitive) {}

  void compile() {
    auto root = parse_alternation();
    if (_at != _pattern.size()) fail("an unmatched ')'");
    _out._accept = add_state();
    _out._start = build(*root, _out._accept);
    Info top = analyse(*root);
    _out._plan = top.exact ? both(std::move(top.match), any_of(*top.exact)) : both(both(std::move(top.match), any_of(top.prefix)), any_of(top.suffix));
  }

 private:
  struct Node {
    enum class Kind { kSet, kConcat, kAlternation, kRepeat } kind = Kind::kSet;
    std::vector<std::pair<char32_t, char32_t>> ranges;
    bool negated = false;
    std::vector<std::unique_ptr<Node>> children;
    std::size_t min = 0;
    std::size_t max = 0;  // kUnbounded for none
  };
  static constexpr std::size_t kUnbounded = static_cast<std::size_t>(-1);

  [[noreturn]] void fail(const std::string& what) const { throw std::invalid_argument("regexp: " + what + " at code point " + std::to_string(_at)); }

  bool at_end() const { return _at >= _pattern.size(); }
  char32_t peek() const { return _pattern[_at]; }

  std::unique_ptr<Node> parse_alternation() {
    auto first = parse_concat();
    if (at_end() || peek() != U'|') return first;
    auto node = std::make_unique<Node>();
    node->kind = Node::Kind::kAlternation;
    node->children.push_back(std::move(first));
    while (!at_end() && peek() == U'|') {
      ++_at;
      node->children.push_back(parse_concat());
    }
    return node;
  }

  std::unique_ptr<Node> parse_concat() {
    auto node = std::make_unique<Node>();
    node->kind = Node::Kind::kConcat;
    while (!at_end() && peek() != U'|' && peek() != U')') node->children.push_back(parse_repeat());
    return node;
  }

  std::size_t parse_count() {
    std::size_t value = 0;
    bool any = false;
    while (!at_end() && peek() >= U'0' && peek() <= U'9') {
      value = value * 10 + (peek() - U'0');
      if (value > kMaxRepetition) fail("a repetition past " + std::to_string(kMaxRepetition));
      any = true;
      ++_at;
    }
    if (!any) fail("a repetition with no count");
    return value;
  }

  std::unique_ptr<Node> parse_repeat() {
    auto node = parse_atom();
    while (!at_end()) {
      const char32_t c = peek();
      std::size_t min = 0, max = 0;
      if (c == U'*') {
        min = 0, max = kUnbounded, ++_at;
      } else if (c == U'+') {
        min = 1, max = kUnbounded, ++_at;
      } else if (c == U'?') {
        min = 0, max = 1, ++_at;
      } else if (c == U'{') {
        ++_at;
        min = parse_count();
        max = min;
        if (!at_end() && peek() == U',') {
          ++_at;
          max = !at_end() && peek() == U'}' ? kUnbounded : parse_count();
        }
        if (at_end() || peek() != U'}') fail("an unclosed '{'");
        ++_at;
        if (max < min) fail("a repetition whose maximum is below its minimum");
      } else {
        break;
      }
      auto repeat = std::make_unique<Node>();
      repeat->kind = Node::Kind::kRepeat;
      repeat->min = min;
      repeat->max = max;
      repeat->children.push_back(std::move(node));
      node = std::move(repeat);
    }
    return node;
  }

  char32_t parse_literal() {
    if (peek() == U'\\') {
      ++_at;
      if (at_end()) fail("a '\\' with nothing after it");
    }
    return _pattern[_at++];
  }

  std::unique_ptr<Node> parse_atom() {
    auto node = std::make_unique<Node>();
    const char32_t c = peek();
    switch (c) {
      case U'(': {
        ++_at;
        node = parse_alternation();
        if (at_end() || peek() != U')') fail("an unclosed '('");
        ++_at;
        return node;
      }
      case U'[':
        ++_at;
        if (!at_end() && peek() == U'^') {
          node->negated = true;
          ++_at;
        }
        while (!at_end() && peek() != U']') {
          const char32_t low = parse_literal();
          char32_t high = low;
          if (_at + 1 < _pattern.size() && peek() == U'-' && _pattern[_at + 1] != U']') {
            ++_at;
            high = parse_literal();
            if (high < low) fail("a class range running backwards");
          }
          node->ranges.emplace_back(low, high);
          if (_case_insensitive && low == high && other_case(low) != low) node->ranges.emplace_back(other_case(low), other_case(low));
        }
        if (at_end()) fail("an unclosed '['");
        if (node->ranges.empty()) fail("an empty class");
        ++_at;
        return node;
      case U'.':
        ++_at;
        node->ranges.emplace_back(0, 0x10FFFF);
        return node;
      case U'*':
      case U'+':
      case U'?':
      case U'{':
        fail("a repetition of nothing");
      case U'~':
      case U'&':
      case U'@':
      case U'<':
      case U'>':
      case U'#':
      case U'"':
        fail(std::string("an operator Fintan does not support ('") + static_cast<char>(c) + "')");
      default: {
        const char32_t literal = parse_literal();
        node->ranges.emplace_back(literal, literal);
        if (_case_insensitive && other_case(literal) != literal) node->ranges.emplace_back(other_case(literal), other_case(literal));
        return node;
      }
    }
  }

  int add_state() {
    if (_out._states.size() >= kMaxRegexpStates) fail("a pattern past " + std::to_string(kMaxRegexpStates) + " states");
    _out._states.emplace_back();
    return static_cast<int>(_out._states.size() - 1);
  }

  int add_split(std::vector<int> targets) {
    const int state = add_state();
    _out._states[static_cast<std::size_t>(state)].targets = std::move(targets);
    return state;
  }

  // The state that starts `node`, matched before going on to `next`.
  int build(const Node& node, int next) {
    switch (node.kind) {
      case Node::Kind::kSet: {
        const int state = add_state();
        auto& built = _out._states[static_cast<std::size_t>(state)];
        built.ranges = node.ranges;
        built.negated = node.negated;
        built.consumes = true;
        built.next = next;
        return state;
      }
      case Node::Kind::kConcat:
        for (auto child = node.children.rbegin(); child != node.children.rend(); ++child) next = build(**child, next);
        return next;
      case Node::Kind::kAlternation: {
        std::vector<int> targets;
        for (const auto& child : node.children) targets.push_back(build(*child, next));
        return add_split(std::move(targets));
      }
      case Node::Kind::kRepeat: {
        const Node& body = *node.children.front();
        if (node.max == kUnbounded) {
          // A loop: from it, the body (back to the loop) or on.
          const int loop = add_split({});
          const int start = build(body, loop);
          _out._states[static_cast<std::size_t>(loop)].targets = {start, next};
          next = loop;
        } else {
          for (std::size_t i = node.min; i < node.max; ++i) next = add_split({build(body, next), next});
        }
        for (std::size_t i = 0; i < node.min; ++i) next = build(body, next);
        return next;
      }
    }
    return next;
  }

  // What the node tells of its matches (see Info).
  Info analyse(const Node& node) const {
    switch (node.kind) {
      case Node::Kind::kSet: {
        if (node.negated) return anything(false);
        std::set<std::string> strings;
        for (const auto& [low, high] : node.ranges) {
          if (high - low >= kMaxExact) return anything(false);
          for (char32_t c = low; c <= high; ++c) {
            if (c == kReplacement) return anything(false);
            strings.insert(fold_ascii(unicode::encode_utf8(std::u32string(1, c))));
          }
          if (strings.size() > kMaxExact) return anything(false);
        }
        return Info{.empty = false, .exact = std::move(strings), .prefix = {}, .suffix = {}, .match = {}};
      }
      case Node::Kind::kConcat: {
        Info out{.empty = true, .exact = std::set<std::string>{""}, .prefix = {}, .suffix = {}, .match = {}};
        for (const auto& child : node.children) out = concat(std::move(out), analyse(*child));
        return out;
      }
      case Node::Kind::kAlternation: {
        Info out = analyse(*node.children.front());
        for (std::size_t i = 1; i < node.children.size(); ++i) out = alternate(std::move(out), analyse(*node.children[i]));
        return out;
      }
      case Node::Kind::kRepeat: {
        Info body = analyse(*node.children.front());
        if (node.min == 0) {
          if (node.max == 1 && body.exact && body.exact->size() < kMaxExact) {
            body.exact->insert("");
            return Info{.empty = true, .exact = std::move(body.exact), .prefix = {}, .suffix = {}, .match = {}};
          }
          return anything(true);
        }
        // One copy or more: every match starts with a copy, ends with one, and holds one.
        if (node.max != 1) inexact(body);
        return body;
      }
    }
    return anything(true);
  }

  CompiledRegexp& _out;
  std::u32string _pattern;
  bool _case_insensitive = false;
  std::size_t _at = 0;
};

CompiledRegexp::CompiledRegexp(std::string_view pattern, bool case_insensitive) {
  check_pattern_length(pattern);
  RegexpCompiler(*this, pattern, case_insensitive).compile();
}

bool CompiledRegexp::matches(std::string_view term) const {
  // Thompson's simulation: the set of states reached so far, each code point stepping every one at once.
  std::vector<char> in_set(_states.size(), 0);
  std::vector<int> current, next, stack;
  const auto add = [&](std::vector<int>& set, int state) {
    stack.push_back(state);
    while (!stack.empty()) {
      const int at = stack.back();
      stack.pop_back();
      if (in_set[static_cast<std::size_t>(at)]) continue;
      in_set[static_cast<std::size_t>(at)] = 1;
      set.push_back(at);
      for (const int target : _states[static_cast<std::size_t>(at)].targets) stack.push_back(target);
    }
  };
  add(current, _start);
  for (const char32_t c : unicode::decode_utf8(term)) {
    std::fill(in_set.begin(), in_set.end(), 0);
    next.clear();
    for (const int at : current) {
      const State& state = _states[static_cast<std::size_t>(at)];
      if (!state.consumes) continue;
      const bool inside = std::any_of(state.ranges.begin(), state.ranges.end(), [c](const auto& range) { return c >= range.first && c <= range.second; });
      if (inside != state.negated) add(next, state.next);
    }
    std::swap(current, next);
    if (current.empty()) return false;
  }
  return std::find(current.begin(), current.end(), _accept) != current.end();
}

bool within_edits(std::string_view a_bytes, std::string_view b_bytes, unsigned max_edits, bool transpositions) {
  if (max_edits > kMaxEdits) throw std::invalid_argument("fuzzy edits " + std::to_string(max_edits) + " past " + std::to_string(kMaxEdits));
  const std::u32string a = unicode::decode_utf8(a_bytes), b = unicode::decode_utf8(b_bytes);
  const std::size_t n = a.size(), m = b.size();
  if ((n > m ? n - m : m - n) > max_edits) return false;
  // The optimal string alignment distance, three rows at a time.
  std::vector<std::size_t> before(m + 1), previous(m + 1), row(m + 1);
  for (std::size_t j = 0; j <= m; ++j) previous[j] = j;
  for (std::size_t i = 1; i <= n; ++i) {
    row[0] = i;
    std::size_t best = row[0];
    for (std::size_t j = 1; j <= m; ++j) {
      const std::size_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
      row[j] = std::min({previous[j] + 1, row[j - 1] + 1, previous[j - 1] + cost});
      if (transpositions && i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) row[j] = std::min(row[j], before[j - 2] + 1);
      best = std::min(best, row[j]);
    }
    if (best > max_edits) return false;
    std::swap(before, previous);
    std::swap(previous, row);
  }
  return previous[m] <= max_edits;
}

}  // namespace fintan::query
