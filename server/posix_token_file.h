//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <filesystem>
#include <string>

#include "server/local_token.h"

// The token file over POSIX: an adapter, listed in the IoC check. A link is never followed, so the file found is the
// one named; it is made with O_EXCL and mode 0600, whatever the umask, in a directory made 0700 when missing.

namespace fintan::server {

class PosixTokenFile : public TokenFile {
 public:
  explicit PosixTokenFile(std::filesystem::path path) : _path(std::move(path)) {}

  std::string where() const override { return _path.string(); }
  TokenFileState read() override;
  void create(const std::string& text) override;

 private:
  const std::filesystem::path _path;
};

}  // namespace fintan::server
