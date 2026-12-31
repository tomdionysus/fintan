//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/posix_token_file.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <system_error>

namespace fintan::server {

namespace {

[[noreturn]] void fail(const std::string& what, const std::filesystem::path& path) {
  throw std::runtime_error(what + " " + path.string() + ": " + std::strerror(errno));
}

// Closes the descriptor however the scope is left.
struct Descriptor {
  int fd = -1;
  ~Descriptor() {
    if (fd >= 0) ::close(fd);
  }
};

}  // namespace

TokenFileState PosixTokenFile::read() {
  TokenFileState out;
  struct stat found{};
  if (::lstat(_path.c_str(), &found) != 0) {
    if (errno == ENOENT) return out;
    fail("cannot see", _path);
  }
  out.exists = true;
  out.regular = S_ISREG(found.st_mode);
  out.mode = static_cast<unsigned>(found.st_mode) & 0777u;
  out.owned = found.st_uid == ::geteuid();
  if (!out.regular) return out;
  // O_NOFOLLOW: a link put there since is refused, not followed.
  Descriptor file{::open(_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC)};
  if (file.fd < 0) fail("cannot open", _path);
  char buffer[256];
  for (;;) {
    const auto got = ::read(file.fd, buffer, sizeof buffer);
    if (got < 0) {
      if (errno == EINTR) continue;
      fail("cannot read", _path);
    }
    if (got == 0) break;
    out.text.append(buffer, static_cast<std::size_t>(got));
    if (out.text.size() > 4096) break;  // no token is this long; enough to refuse it
  }
  return out;
}

void PosixTokenFile::create(const std::string& text) {
  const auto directory = _path.parent_path();
  std::error_code ignored;
  if (!directory.empty() && !std::filesystem::exists(directory, ignored)) {
    std::filesystem::create_directories(directory);
    std::filesystem::permissions(directory, std::filesystem::perms::owner_all);
  }
  Descriptor file{::open(_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)};
  if (file.fd < 0) fail("cannot make", _path);
  // The umask may only narrow 0600; set it again so the mode is exactly that.
  if (::fchmod(file.fd, 0600) != 0) fail("cannot set the mode of", _path);
  try {
    std::size_t written = 0;
    while (written < text.size()) {
      const auto put = ::write(file.fd, text.data() + written, text.size() - written);
      if (put < 0) {
        if (errno == EINTR) continue;
        fail("cannot write", _path);
      }
      written += static_cast<std::size_t>(put);
    }
    if (::fsync(file.fd) != 0) fail("cannot sync", _path);
  } catch (...) {
    // A part of a token would stop the next start; none is made again.
    ::unlink(_path.c_str());
    throw;
  }
}

}  // namespace fintan::server
