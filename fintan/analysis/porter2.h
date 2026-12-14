//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string>
#include <string_view>

namespace fintan::analysis {

// The Snowball English stemmer ("Porter2"), written by hand from Snowball's own definition (algorithms/english.sbl,
// the revision with the "inter" prefix and the "ogist" rule) and checked against Snowball's vocabulary
// (fintan/analysis/data/). Takes a case-folded word in UTF-8; letters outside a to z
// count as consonants, as in Snowball.
std::string stem_english(std::string_view word);

}  // namespace fintan::analysis
