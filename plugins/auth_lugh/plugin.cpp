//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <algorithm>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "dannan/contract/time_source.h"
#include "dannan/identity/crypto.h"
#include "fintand/plugin/authenticator.h"
#include "lugh/client/https.h"
#include "lugh/client/relying_party.h"
#include "plugins/auth_lugh/basic_check.h"
#include "plugins/auth_lugh/key_file.h"
#include "plugins/auth_lugh/ldaps_directory.h"
#include "plugins/auth_lugh/settings.h"
#include "plugins/auth_lugh/token_check.h"
#include "plugins/auth_lugh/token_groups.h"

// The Lugh authenticator plugin's root: the C ABI's one entry, and what it makes and stops. One thread runs the io context
// the keys and groups are fetched and users signed in on; a token is checked on the caller's thread, as that waits on nothing. No exception leaves a
// function the host calls.

namespace fintan::auth_lugh {
namespace {

using Host = fintand_authenticator_host;

fintand_str view(std::string_view text) { return {text.data(), text.size()}; }
std::string_view text(fintand_str given) { return given.size == 0 ? std::string_view() : std::string_view(given.data, given.size); }

void log(const Host& host, std::int32_t level, const std::string& message) { host.log(host.context, level, view(message)); }

class HostTime final : public dannan::contract::TimeSource {
 public:
  explicit HostTime(const Host& host) : _host(host) {}
  dannan::contract::TimePoint now() const noexcept override { return dannan::contract::TimePoint(std::chrono::milliseconds(_host.steady_ms(_host.context))); }
  // The host's clock is the machine's, so one timer does for a wait.
  std::chrono::milliseconds wake_within(std::chrono::milliseconds remaining) const noexcept override { return remaining; }

 private:
  const Host& _host;
};

class HostWall final : public dannan::contract::WallClock {
 public:
  explicit HostWall(const Host& host) : _host(host) {}
  std::uint64_t unix_ms() const noexcept override { return static_cast<std::uint64_t>(_host.wall_ms(_host.context)); }

 private:
  const Host& _host;
};

void answer(const Host& host, std::uint64_t request, const Answer& given) {
  const auto views = [](const std::vector<std::string>& names) {
    std::vector<fintand_str> out;
    out.reserve(names.size());
    for (const auto& name : names) out.push_back(view(name));
    return out;
  };
  const auto scopes = views(given.scopes);
  const auto groups = views(given.groups);
  fintand_identity out{};
  out.verdict = given.verdict == Answer::Verdict::accepted  ? FINTAND_ACCEPTED
                : given.verdict == Answer::Verdict::refused ? FINTAND_REFUSED
                                                            : FINTAND_UNAVAILABLE;
  out.subject = view(given.subject);
  out.scopes = scopes.data();
  out.scope_count = scopes.size();
  out.groups = groups.data();
  out.group_count = groups.size();
  out.why = view(given.why);
  host.answer(host.context, request, &out);
}

// The longest a token waits for its groups: without them it is still good.
constexpr std::chrono::milliseconds kGroupsWithin{2000};

class Plugin {
 public:
  Plugin(const Host& host, Settings settings)
      : _host(host),
        _time(host),
        _wall(host),
        _work(boost::asio::make_work_guard(_io)),
        _https(_io, settings.ca),
        _tokens(_https, _io.get_executor(), {.issuers = settings.issuers, .audience = std::move(settings.audience), .ca_path = {}, .keys = {}}, _time, _wall) {
    if (settings.client) read_groups(*settings.client, settings.issuers);
    if (settings.ldap) {
      _directory.emplace(_io, _time, std::move(settings.ldap->host), settings.ldap->port, settings.ca);
      _basic.emplace(*_directory, _time, std::move(settings.ldap->base_dn), dannan::identity::random_bytes(32));
    }
    _table.abi_version = FINTAND_AUTHENTICATOR_ABI_VERSION;
    _table.instance = this;
    _table.name = view("lugh");
    _table.check_token = &Plugin::check_token;
    _table.check_basic = &Plugin::check_basic;
    _table.stop = &Plugin::stop;
    _tokens.start();
    for (const auto& own : _own) own->start();
    _thread = std::thread([this] { run(); });
  }
  ~Plugin() {
    for (const auto& own : _own) own->stop();
    _tokens.stop();
    _work.reset();
    // A fetch or a sign-in under way is dropped, not waited for.
    _io.stop();
    _thread.join();
  }
  Plugin(const Plugin&) = delete;
  Plugin& operator=(const Plugin&) = delete;

  const fintand_authenticator_plugin* table() const { return &_table; }

 private:
  // One token of the plugin's own for each issuer, as each knows only its own users.
  void read_groups(const Client& client, const std::vector<std::string>& issuers) {
    lugh::client::ClientIdentity identity;
    identity.client_id = client.id;
    identity.method = lugh::client::ClientIdentity::Method::private_key_jwt;
    identity.key = std::make_shared<const dannan::identity::SigningKey>(read_key(client.key));
    identity.kid = client.kid;
    std::map<std::string, TokenGroups::OwnToken> tokens;
    for (const auto& issuer : issuers) {
      const auto source = lugh::client::TokenSource::make(_https, _io.get_executor(),
                                                          {.issuers = {issuer}, .identity = identity, .scopes = {"lugh:directory.read"}}, _time, _wall);
      _own.push_back(source);
      tokens.emplace(issuer, [source]() -> std::variant<std::string, TokenGroups::None> {
        if (auto token = source->current()) return std::move(*token);
        const auto why = source->status().last_error;
        return TokenGroups::None{why.empty() ? "the plugin's own token has not come yet" : "the plugin has no token of its own: " + why};
      });
    }
    _groups.emplace(_https, _io.get_executor(), _time, _wall, std::move(tokens), [this](const std::string& why) { log(_host, FINTAND_LOG_WARNING, why); });
  }

  void run() {
    for (;;) {
      try {
        _io.run();
        return;
      } catch (const std::exception& error) {
        log(_host, FINTAND_LOG_ERROR, std::string("a task of the Lugh plugin's failed: ") + error.what());
      }
    }
  }

  static void unavailable(const Host& host, std::uint64_t request) noexcept {
    const fintand_identity failed{
        .verdict = FINTAND_UNAVAILABLE, .subject = {}, .scopes = {}, .scope_count = 0, .groups = {}, .group_count = 0, .why = view("the check failed")};
    host.answer(host.context, request, &failed);
  }

  static void check_token(void* instance, std::uint64_t request, fintand_str token, std::uint32_t deadline_ms) noexcept {
    auto& self = *static_cast<Plugin*>(instance);
    try {
      auto checked = auth_lugh::check_token(self._tokens, text(token));
      if (!self._groups || !checked.person) return answer(self._host, request, checked.answer);
      // Half, so the answer is back before the host gives up on it.
      const auto within = std::min(kGroupsWithin, std::chrono::milliseconds(deadline_ms / 2));
      boost::asio::post(self._io, [&self, request, within, checked = std::move(checked)] {
        try {
          self._groups->find(checked.issuer, checked.answer.subject, within, [&self, request, found = checked.answer](std::vector<std::string> groups) mutable {
            found.groups = std::move(groups);
            answer(self._host, request, found);
          });
        } catch (...) {
          unavailable(self._host, request);
        }
      });
    } catch (...) {
      unavailable(self._host, request);
    }
  }

  static void check_basic(void* instance, std::uint64_t request, fintand_str user, fintand_str password, std::uint32_t deadline_ms) noexcept {
    auto& self = *static_cast<Plugin*>(instance);
    try {
      if (!self._basic) {
        Answer none;
        none.verdict = Answer::Verdict::refused;
        none.why = "no ldap is set, so only bearer tokens are taken";
        return answer(self._host, request, none);
      }
      boost::asio::post(self._io, [&self, request, name = std::string(text(user)), secret = std::string(text(password)), deadline_ms] {
        try {
          self._basic->check(name, secret, std::chrono::milliseconds(deadline_ms),
                             [&self, request](const Answer& found) { answer(self._host, request, found); });
        } catch (...) {
          unavailable(self._host, request);
        }
      });
    } catch (...) {
      unavailable(self._host, request);
    }
  }

  static void stop(void* instance) noexcept { delete static_cast<Plugin*>(instance); }

  const Host& _host;
  const HostTime _time;
  const HostWall _wall;
  boost::asio::io_context _io;
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> _work;
  lugh::client::HttpsClient _https;
  lugh::client::RelyingParty _tokens;
  // Made together when a client is set; the groups are read on the thread alone.
  std::vector<std::shared_ptr<lugh::client::TokenSource>> _own;
  std::optional<TokenGroups> _groups;
  // Both or neither; used on the thread alone.
  std::optional<LdapsDirectory> _directory;
  std::optional<BasicCheck> _basic;
  fintand_authenticator_plugin _table{};
  // Last made, and joined before anything above goes.
  std::thread _thread;
};

}  // namespace
}  // namespace fintan::auth_lugh

extern "C" __attribute__((visibility("default"))) const fintand_authenticator_plugin* fintand_authenticator_plugin_v1(const fintand_authenticator_host* host) {
  using namespace fintan::auth_lugh;
  try {
    auto settings = read_settings(std::string(text(host->settings)));
    if (const auto* why = std::get_if<std::string>(&settings)) {
      log(*host, FINTAND_LOG_ERROR, "auth.plugin.settings: " + *why);
      return nullptr;
    }
    // Freed by its own stop().
    auto plugin = std::make_unique<Plugin>(*host, std::get<Settings>(std::move(settings)));
    return plugin.release()->table();
  } catch (const std::exception& error) {
    const std::string_view why = error.what();
    host->log(host->context, FINTAND_LOG_ERROR, view(why));
  } catch (...) {
    host->log(host->context, FINTAND_LOG_ERROR, view("the Lugh plugin could not start"));
  }
  return nullptr;
}
