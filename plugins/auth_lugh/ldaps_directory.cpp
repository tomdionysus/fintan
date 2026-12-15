//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "plugins/auth_lugh/ldaps_directory.h"

#include <array>
#include <boost/asio/buffer.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/write.hpp>
#include <optional>
#include <utility>

#include "dannan/listen/stream.h"
#include "plugins/auth_lugh/ldap.h"

namespace fintan::auth_lugh {

namespace {

using dannan::listen::Stream;
using Verdict = Answer::Verdict;

constexpr std::uint8_t kBindId = 1;
constexpr std::uint8_t kReadId = 2;
constexpr std::uint8_t kUnbindId = 3;

// One sign-in: bind, read the entry, unbind. Everything runs on one strand, the stream's too, and the deadline cuts it.
class Exchange : public std::enable_shared_from_this<Exchange> {
 public:
  Exchange(boost::asio::io_context& io, std::string dn, std::string password, std::function<void(Answer)> done)
      : _strand(boost::asio::make_strand(io)), _timer(_strand), _dn(std::move(dn)), _password(std::move(password)), _done(std::move(done)) {}

  void start(dannan::listen::StreamConnector& connector, const std::string& host, std::uint16_t port, dannan::listen::ClientTls tls,
             std::chrono::milliseconds deadline) {
    boost::asio::dispatch(_strand, [self = shared_from_this(), deadline] {
      self->_timer.expires_after(deadline);
      self->_timer.async_wait([self](boost::system::error_code waited) {
        if (!waited) self->unavailable("Lugh did not answer in time");
      });
    });
    connector.connect(_strand, host, port, std::move(tls), deadline, [self = shared_from_this()](std::shared_ptr<Stream> stream, const std::string& why) {
      if (!stream) return self->unavailable("Lugh cannot be reached: " + why);
      if (!self->_done) return stream->abort();
      self->_stream = std::move(stream);
      self->write(ldap::bind_request(kBindId, self->_dn, self->_password));
    });
  }

 private:
  void write(std::string request) {
    _request = std::move(request);
    boost::asio::async_write(*_stream, boost::asio::buffer(_request), [self = shared_from_this()](boost::system::error_code error, std::size_t) {
      if (error) return self->unavailable("the request to Lugh could not be sent");
      self->read();
    });
  }

  void read() {
    if (!_done) return;
    auto taken = ldap::take(_held);
    if (taken.state == ldap::Taken::State::invalid) return unavailable("Lugh's answer cannot be read");
    if (taken.state == ldap::Taken::State::message) return hear(std::move(taken.message));
    _stream->async_read_some(boost::asio::buffer(_chunk), [self = shared_from_this()](boost::system::error_code error, std::size_t size) {
      if (error) return self->unavailable("Lugh ended the connection");
      self->_held.append(self->_chunk.data(), size);
      self->read();
    });
  }

  void hear(ldap::Message message) {
    if (!_bound) {
      if (message.id != kBindId || message.op != ldap::kBindResponse) return unavailable("Lugh answered something other than the bind");
      if (message.code == ldap::kInvalidCredentials || message.code == ldap::kInappropriateAuthentication) {
        return finish({.verdict = Verdict::refused, .subject = {}, .scopes = {}, .groups = {}, .why = "Lugh refused the user and password"});
      }
      if (message.code != ldap::kSuccess) return unavailable("Lugh answered the bind with code " + std::to_string(message.code));
      _bound = true;
      return write(ldap::read_request(kReadId, _dn, {"entryUUID", "memberOf"}));
    }
    if (message.id != kReadId) return unavailable("Lugh answered something other than the search");
    if (message.op == ldap::kSearchEntry) {
      for (auto& [type, values] : message.attributes) {
        if (type == "entryUUID" && values.size() == 1) _found.subject = std::move(values.front());
        if (type != "memberOf") continue;
        for (const auto& dn : values) {
          if (auto name = ldap::group_name(dn)) _found.groups.push_back(std::move(*name));
        }
      }
      return read();
    }
    if (message.op != ldap::kSearchDone || message.code != ldap::kSuccess) return unavailable("Lugh did not give the user's own entry");
    if (_found.subject.empty()) return unavailable("the user's own entry has no entryUUID");
    _found.verdict = Verdict::accepted;
    finish(std::move(_found));
  }

  void unavailable(std::string why) { finish({.verdict = Verdict::unavailable, .subject = {}, .scopes = {}, .groups = {}, .why = std::move(why)}); }

  void finish(Answer answer) {
    if (!_done) return;
    _timer.cancel();
    if (_stream) {
      if (answer.verdict == Verdict::unavailable) {
        _stream->abort();
      } else {
        _stream->send(ldap::unbind_request(kUnbindId));
        _stream->close();
      }
    }
    const auto done = std::exchange(_done, nullptr);
    done(std::move(answer));
  }

  boost::asio::strand<boost::asio::io_context::executor_type> _strand;
  boost::asio::steady_timer _timer;
  const std::string _dn;
  const std::string _password;
  // Emptied when it is told: the exchange is over.
  std::function<void(Answer)> _done;
  std::shared_ptr<Stream> _stream;
  std::string _request;
  std::array<char, 4096> _chunk{};
  std::string _held;
  bool _bound = false;
  Answer _found;
};

dannan::listen::ConnectorConfig connector_config() {
  dannan::listen::ConnectorConfig out;
  out.name = "lugh-ldaps";
  // The exchange's own strand carries its stream, its timer and its callbacks.
  out.strand_per_stream = false;
  return out;
}

}  // namespace

LdapsDirectory::LdapsDirectory(boost::asio::io_context& io, const dannan::contract::TimeSource& time, std::string host, std::uint16_t port,
                               const std::string& ca)
    : _io(io),
      _host(std::move(host)),
      _port(port),
      _trust(std::make_shared<const dannan::listen::ClientTrust>(ca)),
      _connector(io, connector_config(), &time) {}

void LdapsDirectory::sign_in(std::string dn, std::string password, std::chrono::milliseconds deadline, std::function<void(Answer)> done) {
  dannan::listen::ClientTls tls;
  tls.trust = _trust;
  tls.minimum = dannan::listen::TlsVersion::tls13;
  boost::asio::post(_io, [exchange = std::make_shared<Exchange>(_io, std::move(dn), std::move(password), std::move(done)), this, tls = std::move(tls),
                          deadline] { exchange->start(_connector, _host, _port, tls, deadline); });
}

}  // namespace fintan::auth_lugh
