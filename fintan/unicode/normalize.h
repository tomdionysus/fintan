//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string>
#include <string_view>

namespace fintan::unicode {

// The normalization forms of UAX #15, on the tables of the Unicode version in fintan/unicode/data/.
std::u32string nfd(std::u32string_view text);
std::u32string nfc(std::u32string_view text);
std::u32string nfkd(std::u32string_view text);
std::u32string nfkc(std::u32string_view text);

// toNFKC_Casefold of UAX #44 (Unicode chapter 3.13): each code point of the NFD form mapped by NFKC_Casefold, then
// NFC. Case, compatibility variants and default ignorables fold away, so "Strasse" with a sharp s, "STRASSE" and
// "strasse" are one term. Idempotent.
std::u32string nfkc_casefold(std::u32string_view text);

}  // namespace fintan::unicode
