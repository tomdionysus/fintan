//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/version.h"

#include "dagda/version.h"
#include "dannan/version.h"

namespace fintan {

const char* library_version() noexcept { return kVersion; }

const char* dannan_version_built_against() noexcept { return dannan::kVersion; }

const char* dagda_version_built_against() noexcept { return dagda::kVersion; }

}  // namespace fintan
