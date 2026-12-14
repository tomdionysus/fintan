//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The server, and its composition root: the one place that names the concrete adapters, constructs them, wires them
// and stops them in reverse order. Until the server's steps (TODO/2026-12-14-design.md, section 8) it only says what
// it is.

#include <iostream>
#include <string_view>

#include "fintan/version.h"

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--version") {
    std::cout << "fintand " << fintan::kVersion << " (Dannan " << fintan::dannan_version_built_against() << ", Dagda " << fintan::dagda_version_built_against()
              << ")\n";
    return 0;
  }
  std::cerr << "usage: fintand --version\n";
  return 2;
}
