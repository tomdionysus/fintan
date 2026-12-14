//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

// The source tree as the IoC and dependency checks read it: which files they check, and their text with the comments
// blanked, since a comment naming getenv is not a call and one naming a header is not an include.

#include <filesystem>
#include <string>
#include <vector>

namespace fintan::test {

// The text with // and /* */ comments blanked, line breaks kept, string literals kept.
std::string strip_comments(const std::string& text);

// Every .cpp and .h under the given top-level directories, by repository-relative path, sorted; the tests and fuzz
// targets (fintan/test/, fintan/fuzz/) are not the service and are left out.
std::vector<std::string> service_sources(const std::filesystem::path& root, const std::vector<std::string>& tops);

// A file's whole text.
std::string read_file(const std::filesystem::path& path);

}  // namespace fintan::test
