//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// Built against the installed package: the installed headers, Dagda's and Dannan's through them, and the library's
// own version at run time, which must be the one the headers and the caller name.
#include <cstdio>
#include <cstring>

#include "dagda/version.h"
#include "dannan/version.h"
#include "fintan/version.h"

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const char* version = fintan::library_version();
  std::printf("consumer linked fintan %s (Dannan %s, Dagda %s)\n", version, dannan::kVersion, dagda::kVersion);
  if (std::strcmp(version, fintan::kVersion) != 0) return 1;
  return std::strcmp(version, argv[1]) == 0 ? 0 : 1;
}
