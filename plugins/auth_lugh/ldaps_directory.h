//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "dannan/contract/time_source.h"
#include "dannan/listen/connector.h"
#include "plugins/auth_lugh/directory.h"

namespace fintan::auth_lugh {

// Lugh over LDAPS: a connection for each sign-in, as a bind is the connection's. TLS 1.3 only, the server's chain and name
// checked, and no RSA.
class LdapsDirectory final : public Directory {
 public:
  // `ca` is a PEM bundle of the roots trusted, or empty for the system's; one that cannot be read throws. Both references
  // outlive this.
  LdapsDirectory(boost::asio::io_context& io, const dannan::contract::TimeSource& time, std::string host, std::uint16_t port, const std::string& ca);

  void sign_in(std::string dn, std::string password, std::chrono::milliseconds deadline, std::function<void(Answer)> done) override;

 private:
  boost::asio::io_context& _io;
  const std::string _host;
  const std::uint16_t _port;
  const std::shared_ptr<const dannan::listen::ClientTrust> _trust;
  dannan::listen::StreamConnector _connector;
};

}  // namespace fintan::auth_lugh
