//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/ip/address.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// A local node's token (design 9.2, Tom's ruling of 2026-12-31): a single-user node, started by the program that uses
// it, sets auth.local_token, and that program reads the token from <cluster.state>/local-token and sends it as a
// Bearer credential from loopback. The file is made at first start from the OS random source, mode 0600, owned by the
// node's user; a node finding it wider or another user's refuses to start. Nothing here prints the token.

namespace fintan::server {

// The token file as found: whether it exists, is a regular file, its permission bits, whether the node's user owns it,
// and what it holds.
struct TokenFileState {
  bool exists = false;
  bool regular = false;
  unsigned mode = 0;  // the permission bits, 0777 at most
  bool owned = false;
  std::string text;
};

// The port over the token file. Its adapter is PosixTokenFile.
class TokenFile {
 public:
  virtual ~TokenFile() = default;

  // Where it is, for what is logged.
  virtual std::string where() const = 0;
  // Throws, saying why, when it cannot be read; a file that is not there is no throw.
  virtual TokenFileState read() = 0;
  // Makes it holding `text`, mode 0600, only if it is not there. Throws, saying why, when it cannot.
  virtual void create(const std::string& text) = 0;
};

// The bytes of the token drawn from the OS random source, and its length as text.
inline constexpr std::size_t kTokenBytes = 32;
inline constexpr std::size_t kTokenLength = 43;  // base64url, unpadded

// The token the file holds, or, when there is none, one made from `random` (kTokenBytes of the OS random source) and
// written there first. Throws dannan::config::ConfigError, naming the file and never the token, when the file is not a
// regular one, is wider than 0600, is another user's, or holds anything but one token (a newline after it is taken).
std::string local_token(TokenFile& file, const std::function<std::vector<std::uint8_t>(std::size_t)>& random);

// Whether a peer's address is this machine's own: 127.0.0.0/8, ::1, or 127.0.0.0/8 mapped into IPv6.
bool is_loopback(const boost::asio::ip::address& address);

}  // namespace fintan::server
