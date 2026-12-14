//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

namespace fintan::unicode {

// The word boundaries of UAX #29 (rules WB1 to WB999, default tailoring): positions in the text, in order, from 0 to
// its size inclusive. An empty text has the one boundary 0.
std::vector<std::size_t> word_boundaries(std::u32string_view text);

// A segment of the text, [begin, end) in code points.
struct Segment {
  std::size_t begin = 0;
  std::size_t end = 0;
};

// The words of the text: the segments between boundaries that hold a letter or a number (general category L or N), so
// spaces, punctuation and emoji are not words.
std::vector<Segment> words(std::u32string_view text);

}  // namespace fintan::unicode
