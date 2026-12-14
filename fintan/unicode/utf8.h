//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace fintan::unicode {

// UTF-8 to code points. Never fails: each maximal subpart of an ill-formed sequence becomes one U+FFFD, as the Unicode
// Standard recommends (section 3.9), so any bytes a host hands over are indexed and not refused.
std::u32string decode_utf8(std::string_view bytes);

// The same, with the byte where each code point starts: starts[i] for code point i, and one more, the size of the bytes.
std::u32string decode_utf8(std::string_view bytes, std::vector<std::size_t>& starts);

// Code points to UTF-8. A surrogate or a value past U+10FFFF, which is no scalar value, is written as U+FFFD.
std::string encode_utf8(std::u32string_view text);

}  // namespace fintan::unicode
