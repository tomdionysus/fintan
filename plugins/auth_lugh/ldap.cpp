//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "plugins/auth_lugh/ldap.h"

namespace fintan::auth_lugh::ldap {

namespace {

constexpr std::uint8_t kInteger = 0x02;
constexpr std::uint8_t kOctets = 0x04;
constexpr std::uint8_t kEnumerated = 0x0a;
constexpr std::uint8_t kBoolean = 0x01;
constexpr std::uint8_t kSequence = 0x30;
constexpr std::uint8_t kSet = 0x31;

char byte(std::size_t value) { return static_cast<char>(static_cast<unsigned char>(value & 0xffu)); }

std::string element(std::uint8_t tag, std::string_view content) {
  std::string out(1, byte(tag));
  if (content.size() < 0x80) {
    out.push_back(byte(content.size()));
  } else {
    std::string length;
    for (auto rest = content.size(); rest > 0; rest >>= 8) length.insert(length.begin(), byte(rest));
    out.push_back(byte(0x80u | length.size()));
    out += length;
  }
  out += content;
  return out;
}

std::string message(std::uint8_t id, const std::string& operation) {
  return element(kSequence, element(kInteger, std::string(1, byte(id & 0x7fu))) + operation);
}

struct Element {
  std::uint8_t tag = 0;
  std::string_view content;
  // The whole of it, tag and length included.
  std::size_t size = 0;
};

// The element `bytes` starts with. Not all there: `size` is more than there is, as far as is known.
std::optional<Element> first(std::string_view bytes) {
  if (bytes.size() < 2) return Element{.tag = 0, .content = {}, .size = 2};
  const auto at = [&](std::size_t i) { return static_cast<unsigned char>(bytes[i]); };
  // No tag of LDAP's needs a second byte.
  if ((at(0) & 0x1fu) == 0x1fu) return std::nullopt;
  std::size_t header = 2;
  std::size_t length = at(1);
  if (length >= 0x80) {
    const std::size_t count = length & 0x7fu;
    if (count == 0 || count > 4) return std::nullopt;
    header += count;
    if (bytes.size() < header) return Element{.tag = 0, .content = {}, .size = header};
    length = 0;
    for (std::size_t i = 2; i < header; ++i) length = (length << 8) | at(i);
  }
  Element out{.tag = at(0), .content = {}, .size = header + length};
  if (bytes.size() >= out.size) out.content = bytes.substr(header, length);
  return out;
}

// The next element of a content that is all there, of this tag when one is given.
std::optional<Element> next(std::string_view& rest, std::optional<std::uint8_t> tag = std::nullopt) {
  const auto out = first(rest);
  if (!out || out->size > rest.size() || (tag && out->tag != *tag)) return std::nullopt;
  rest.remove_prefix(out->size);
  return out;
}

std::optional<std::int64_t> integer(std::string_view content) {
  if (content.empty() || content.size() > 4) return std::nullopt;
  std::int64_t out = (static_cast<unsigned char>(content[0]) & 0x80u) != 0 ? -1 : 0;
  for (const char c : content) out = out * 256 + static_cast<unsigned char>(c);
  return out;
}

bool read_entry(std::string_view body, Message& out) {
  if (!next(body, kOctets)) return false;
  const auto listed = next(body, kSequence);
  if (!listed) return false;
  for (auto rest = listed->content; !rest.empty();) {
    const auto attribute = next(rest, kSequence);
    if (!attribute) return false;
    auto parts = attribute->content;
    const auto type = next(parts, kOctets);
    const auto values = next(parts, kSet);
    if (!type || !values) return false;
    std::vector<std::string> kept;
    for (auto each = values->content; !each.empty();) {
      const auto value = next(each, kOctets);
      if (!value) return false;
      kept.emplace_back(value->content);
    }
    out.attributes.emplace_back(std::string(type->content), std::move(kept));
  }
  return true;
}

std::optional<Message> read_message(std::string_view content) {
  Message out;
  const auto id = next(content, kInteger);
  const auto operation = next(content);
  if (!id || !operation) return std::nullopt;
  const auto number = integer(id->content);
  if (!number) return std::nullopt;
  out.id = *number;
  out.op = operation->tag;
  auto body = operation->content;
  if (out.op == kSearchEntry) return read_entry(body, out) ? std::optional(std::move(out)) : std::nullopt;
  if (out.op != kBindResponse && out.op != kSearchDone) return out;
  const auto result = next(body, kEnumerated);
  const auto code = result ? integer(result->content) : std::nullopt;
  if (!code) return std::nullopt;
  out.code = *code;
  return out;
}

int hex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

}  // namespace

std::string bind_request(std::uint8_t id, std::string_view dn, std::string_view password) {
  return message(id, element(0x60, element(kInteger, "\x03") + element(kOctets, dn) + element(0x80, password)));
}

std::string read_request(std::uint8_t id, std::string_view dn, const std::vector<std::string>& attributes) {
  const std::string zero(1, '\0');
  std::string types;
  for (const auto& type : attributes) types += element(kOctets, type);
  // Scope base, no dereferencing, no limits, types and values, any object class.
  return message(id, element(0x63, element(kOctets, dn) + element(kEnumerated, zero) + element(kEnumerated, zero) + element(kInteger, zero) +
                                       element(kInteger, zero) + element(kBoolean, zero) + element(0x87, "objectClass") + element(kSequence, types)));
}

std::string unbind_request(std::uint8_t id) { return message(id, element(0x42, "")); }

Taken take(std::string& held) {
  // Said at once: read as a length, the next byte of something else could ask for more than will ever come.
  if (!held.empty() && static_cast<unsigned char>(held.front()) != kSequence) return {};
  const auto whole = first(held);
  if (!whole || whole->size > kMostMessageBytes) return {};
  if (whole->size > held.size()) return {.state = Taken::State::more, .message = {}};
  auto read = read_message(whole->content);
  if (!read) return {};
  held.erase(0, whole->size);
  return {.state = Taken::State::message, .message = std::move(*read)};
}

std::string escaped(std::string_view value) {
  constexpr std::string_view kSpecial = "\"+,;<>\\";
  std::string out;
  for (std::size_t i = 0; i < value.size(); ++i) {
    const char c = value[i];
    const bool edge = c == ' ' && (i == 0 || i + 1 == value.size());
    if (kSpecial.find(c) != std::string_view::npos || edge || (c == '#' && i == 0)) out.push_back('\\');
    out.push_back(c);
  }
  return out;
}

std::optional<std::string> group_name(std::string_view dn) {
  if (dn.size() < 3 || (dn[0] != 'c' && dn[0] != 'C') || (dn[1] != 'n' && dn[1] != 'N') || dn[2] != '=') return std::nullopt;
  std::string out;
  for (std::size_t i = 3; i < dn.size() && dn[i] != ','; ++i) {
    if (dn[i] != '\\') {
      out.push_back(dn[i]);
      continue;
    }
    if (++i == dn.size()) return std::nullopt;
    const int high = hex(dn[i]);
    if (high < 0) {
      out.push_back(dn[i]);
      continue;
    }
    const int low = i + 1 < dn.size() ? hex(dn[i + 1]) : -1;
    if (low < 0) return std::nullopt;
    out.push_back(byte(static_cast<std::size_t>(high * 16 + low)));
    ++i;
  }
  if (out.empty()) return std::nullopt;
  return out;
}

}  // namespace fintan::auth_lugh::ldap
