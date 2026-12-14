//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The version rule (CONTRIBUTING.md, "Tags and releases"): the tag, project(fintan VERSION) and --version are one
// number, carried by the generated header and by the library at run time; and the build links the minors of Dannan
// and Dagda it pins, since those keep their ABI within a minor and only within it.

#include "fintan/version.h"

#include <gtest/gtest.h>

#include <string>

namespace {

// "0.14.2" -> "0.14."
std::string minor_prefix(const std::string& version) { return version.substr(0, version.rfind('.') + 1); }

}  // namespace

TEST(Version, TheHeaderCarriesTheProjectsNumber) {
  EXPECT_STREQ(fintan::kVersion, FINTAN_PROJECT_VERSION);
  EXPECT_EQ(std::to_string(fintan::kVersionMajor) + "." + std::to_string(fintan::kVersionMinor) + "." + std::to_string(fintan::kVersionPatch),
            fintan::kVersion);
}

TEST(Version, TheLibraryIsTheOneTheHeadersDescribe) { EXPECT_STREQ(fintan::library_version(), fintan::kVersion); }

TEST(Version, BuiltOnThePinnedMinorsOfDannanAndDagda) {
  const std::string dannan = fintan::dannan_version_built_against();
  const std::string dagda = fintan::dagda_version_built_against();
  EXPECT_EQ(dannan.rfind(minor_prefix(FINTAN_DANNAN_MINIMUM), 0), 0u) << "Dannan " << dannan;
  EXPECT_EQ(dagda.rfind(minor_prefix(FINTAN_DAGDA_MINIMUM), 0), 0u) << "Dagda " << dagda;
}
