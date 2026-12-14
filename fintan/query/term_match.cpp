//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/query/term_match.h"

#include <algorithm>
#include <memory>
#include <stdexcept>

#include "fintan/unicode/utf8.h"

namespace fintan::query {
namespace {

void check_pattern_length(std::string_view pattern) {
  if (pattern.size() > kMaxPatternBytes)
    throw std::invalid_argument("pattern is " + std::to_string(pattern.size()) + " bytes, past " + std::to_string(kMaxPatternBytes));
}

}  // namespace

bool wildcard_matches(std::string_view pattern_bytes, std::string_view term_bytes) {
  check_pattern_length(pattern_bytes);
  // The pattern as code points, each marked literal or wild.
  struct Unit {
    char32_t code_point;
    bool literal;
  };
  std::vector<Unit> pattern;
  const std::u32string decoded = unicode::decode_utf8(pattern_bytes);
  for (std::size_t i = 0; i < decoded.size(); ++i) {
    if (decoded[i] == U'\\' && i + 1 < decoded.size()) {
      pattern.push_back({decoded[++i], true});
    } else {
      pattern.push_back({decoded[i], decoded[i] != U'*' && decoded[i] != U'?'});
    }
  }
  const std::u32string term = unicode::decode_utf8(term_bytes);
  // matched[j]: the pattern's first j units match the term's first i code points, row by row over i.
  std::vector<char> matched(pattern.size() + 1, 0), next(pattern.size() + 1, 0);
  matched[0] = 1;
  for (std::size_t j = 0; j < pattern.size() && !pattern[j].literal && pattern[j].code_point == U'*'; ++j) matched[j + 1] = 1;
  for (const char32_t c : term) {
    std::fill(next.begin(), next.end(), 0);
    for (std::size_t j = 0; j < pattern.size(); ++j) {
      const Unit& unit = pattern[j];
      if (!unit.literal && unit.code_point == U'*') {
        next[j + 1] = static_cast<char>(next[j] || matched[j + 1] || matched[j]);
      } else if (matched[j] && (!unit.literal || unit.code_point == c)) {
        next[j + 1] = 1;
      }
    }
    std::swap(matched, next);
  }
  return matched[pattern.size()] != 0;
}

// Parses a pattern to a tree, then builds the automaton from it back to front: each node is built given the state it
// continues to, so a repetition builds its body afresh for each copy.
class RegexpCompiler {
 public:
  RegexpCompiler(CompiledRegexp& out, std::string_view pattern) : _out(out), _pattern(unicode::decode_utf8(pattern)) {}

  void compile() {
    auto root = parse_alternation();
    if (_at != _pattern.size()) fail("an unmatched ')'");
    _out._accept = add_state();
    _out._start = build(*root, _out._accept);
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

  CompiledRegexp& _out;
  std::u32string _pattern;
  std::size_t _at = 0;
};

CompiledRegexp::CompiledRegexp(std::string_view pattern) {
  check_pattern_length(pattern);
  RegexpCompiler(*this, pattern).compile();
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
