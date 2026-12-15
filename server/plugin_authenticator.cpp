//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/plugin_authenticator.h"

#include <algorithm>
#include <boost/asio/post.hpp>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "dannan/contract/thread_safety.h"
#include "dannan/contract/time_wait.h"

namespace fintan::server {

namespace {

using dannan::contract::Lock;
using dannan::contract::Mutex;
using dannan::status::LogLevel;

constexpr std::size_t kMaxPluginName = 64;
constexpr std::size_t kMaxLog = 4096;

fintand_str view(std::string_view text) { return {text.data(), text.size()}; }

// The text, none when it is past `max` or NULL with a size.
std::optional<std::string> read(fintand_str text, std::size_t max) {
  if (text.size == 0) return std::string();
  if (text.data == nullptr || text.size > max) return std::nullopt;
  return std::string(text.data, text.size);
}

// What the plugin says for the log, cut where it is too long.
std::string read_log(fintand_str text) {
  if (text.data == nullptr) return {};
  return std::string(text.data, std::min(text.size, kMaxLog));
}

// Why the plugin's table cannot be used, or empty.
std::string check_table(const fintand_authenticator_plugin* table) {
  if (table == nullptr) return "the authenticator plugin did not start";
  if (table->abi_version != FINTAND_AUTHENTICATOR_ABI_VERSION) {
    return "the authenticator plugin's ABI version is " + std::to_string(table->abi_version) + ", and fintand knows only " +
           std::to_string(FINTAND_AUTHENTICATOR_ABI_VERSION);
  }
  if (table->check_token == nullptr) return "the authenticator plugin has no check_token";
  if (table->check_basic == nullptr) return "the authenticator plugin has no check_basic";
  if (table->stop == nullptr) return "the authenticator plugin has no stop";
  const auto name = read(table->name, kMaxPluginName);
  if (!name || name->empty() || !std::all_of(name->begin(), name->end(), [](char c) { return c >= 0x20 && c < 0x7f; })) {
    return "the authenticator plugin's name is not 1 to 64 printable characters";
  }
  return {};
}

struct Answer {
  Identity identity;
  std::string why;
};

Answer unreadable(const std::string& why) { return {{}, "its answer could not be read: " + why}; }

// The names, none when there are too many or one cannot be read or is empty.
std::optional<std::vector<std::string>> read_names(const fintand_str* names, std::size_t count) {
  if (count > FINTAND_MAX_NAMES || (count > 0 && names == nullptr)) return std::nullopt;
  std::vector<std::string> out;
  out.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    auto name = read(names[i], FINTAND_MAX_NAME);
    if (!name || name->empty()) return std::nullopt;
    out.push_back(std::move(*name));
  }
  return out;
}

Answer read_answer(const fintand_identity* given) {
  if (given == nullptr) return unreadable("it is NULL");
  Answer out;
  out.why = read_log(given->why);
  if (given->verdict == FINTAND_UNAVAILABLE) return out;
  if (given->verdict == FINTAND_REFUSED) {
    out.identity.verdict = Verdict::refused;
    return out;
  }
  if (given->verdict != FINTAND_ACCEPTED) return unreadable("a verdict of " + std::to_string(given->verdict));
  auto subject = read(given->subject, FINTAND_MAX_NAME);
  if (!subject || subject->empty()) return unreadable("accepted without a subject");
  auto scopes = read_names(given->scopes, given->scope_count);
  if (!scopes) return unreadable("its scopes");
  auto groups = read_names(given->groups, given->group_count);
  if (!groups) return unreadable("its groups");
  out.identity.verdict = Verdict::accepted;
  out.identity.principal.subject = std::move(*subject);
  out.identity.principal.scopes = {scopes->begin(), scopes->end()};
  out.identity.principal.groups = {groups->begin(), groups->end()};
  return out;
}

LogLevel log_level(std::int32_t level) {
  switch (level) {
    case FINTAND_LOG_DEBUG:
      return LogLevel::debug;
    case FINTAND_LOG_INFO:
      return LogLevel::info;
    case FINTAND_LOG_ERROR:
      return LogLevel::error;
    default:
      return LogLevel::warn;
  }
}

std::uint32_t deadline_ms(std::chrono::milliseconds deadline) {
  return static_cast<std::uint32_t>(std::clamp<std::int64_t>(deadline.count(), 0, std::numeric_limits<std::uint32_t>::max()));
}

}  // namespace

class PluginAuthenticator::Core : public std::enable_shared_from_this<Core> {
 public:
  Core(fintand_authenticator_plugin_entry entry, std::string settings, Host host) : _entry(entry), _settings(std::move(settings)), _host(std::move(host)) {
    _table.abi_version = FINTAND_AUTHENTICATOR_ABI_VERSION;
    _table.context = this;
    _table.log = &Core::host_log;
    _table.wall_ms = &Core::host_wall_ms;
    _table.steady_ms = &Core::host_steady_ms;
    _table.answer = &Core::host_answer;
    _table.settings = view(_settings);
  }

  std::string start() {
    {
      Lock lock(_mutex);
      if (_started) return "the authenticator plugin was started twice";
      _started = true;
    }
    const auto* table = _entry != nullptr ? _entry(&_table) : nullptr;
    if (auto why = check_table(table); !why.empty()) return why;
    _host.log.info("the authenticator plugin " + std::string(table->name.data, table->name.size) + " started");
    Lock lock(_mutex);
    _plugin = table;
    return {};
  }

  void stop() {
    const fintand_authenticator_plugin* plugin = nullptr;
    {
      Lock lock(_mutex);
      _started = true;
      plugin = std::exchange(_plugin, nullptr);
      // No check begins now; those under way end first.
      _idle.wait(lock.native(), [&]() DANNAN_REQUIRES(_mutex) { return _inside == 0; });
    }
    if (plugin == nullptr) return;
    plugin->stop(plugin->instance);
    std::map<std::uint64_t, Pending> left;
    {
      Lock lock(_mutex);
      left.swap(_pending);
    }
    for (auto& [id, pending] : left) {
      if (pending.wait) pending.wait->cancel();
      give(std::move(pending.done), {});
    }
    _host.log.info("the authenticator plugin stopped");
  }

  void authenticate(const Credentials& credentials, std::function<void(Identity)> done) {
    const fintand_authenticator_plugin* plugin = nullptr;
    std::uint64_t id = 0;
    {
      Lock lock(_mutex);
      plugin = _plugin;
      if (plugin != nullptr) {
        id = _next++;
        ++_inside;
        _pending.emplace(id, Pending{std::move(done), nullptr});
      }
    }
    if (plugin == nullptr) {
      give(std::move(done), {});
      return;
    }
    auto wait = dannan::contract::TimeWait::start(_host.executor, _host.time, _host.time.now() + _host.deadline, [weak = weak_from_this(), id] {
      if (const auto self = weak.lock()) self->expire(id);
    });
    {
      Lock lock(_mutex);
      // Gone already only if the deadline has passed.
      if (const auto it = _pending.find(id); it != _pending.end()) it->second.wait = std::move(wait);
    }
    if (credentials.kind == Credentials::Kind::bearer) {
      plugin->check_token(plugin->instance, id, view(credentials.secret), deadline_ms(_host.deadline));
    } else {
      plugin->check_basic(plugin->instance, id, view(credentials.user), view(credentials.secret), deadline_ms(_host.deadline));
    }
    Lock lock(_mutex);
    if (--_inside == 0) _idle.notify_all();
  }

 private:
  struct Pending {
    std::function<void(Identity)> done;
    std::shared_ptr<dannan::contract::TimeWait> wait;
  };

  static Core& from(void* context) { return *static_cast<Core*>(context); }

  // Posted, so the caller's continuation never runs, or throws, inside the plugin's call.
  void give(std::function<void(Identity)> done, Identity identity) {
    boost::asio::post(_host.executor, [done = std::move(done), identity = std::move(identity)]() mutable { done(std::move(identity)); });
  }

  // The open request, taken; none when it is not open.
  std::optional<Pending> take(std::uint64_t id) {
    Lock lock(_mutex);
    const auto it = _pending.find(id);
    if (it == _pending.end()) return std::nullopt;
    std::optional<Pending> out(std::move(it->second));
    _pending.erase(it);
    return out;
  }

  void expire(std::uint64_t id) {
    auto pending = take(id);
    if (!pending) return;
    _host.log.warn("the authenticator plugin did not answer request " + std::to_string(id) + " within its deadline");
    give(std::move(pending->done), {});
  }

  // The host's functions, which the plugin's C calls: nothing may be thrown through it.
  static void host_log(void* context, std::int32_t level, fintand_str message) noexcept { from(context)._host.log.log(log_level(level), read_log(message)); }

  static std::int64_t host_wall_ms(void* context) noexcept { return static_cast<std::int64_t>(from(context)._host.wall.unix_ms()); }

  static std::int64_t host_steady_ms(void* context) noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(from(context)._host.time.now().time_since_epoch()).count();
  }

  static void host_answer(void* context, std::uint64_t request, const fintand_identity* identity) noexcept {
    auto& core = from(context);
    auto pending = core.take(request);
    if (!pending) {
      core._host.log.debug("the authenticator plugin answered request " + std::to_string(request) + ", which is not open; ignored");
      return;
    }
    if (pending->wait) pending->wait->cancel();
    auto answer = read_answer(identity);
    if (answer.identity.verdict == Verdict::unavailable) {
      core._host.log.warn("the authenticator plugin could not check request " + std::to_string(request) + ": " + answer.why);
    } else if (answer.identity.verdict == Verdict::refused) {
      core._host.log.debug("the authenticator plugin refused request " + std::to_string(request) + ": " + answer.why);
    }
    core.give(std::move(pending->done), std::move(answer.identity));
  }

  const fintand_authenticator_plugin_entry _entry;
  const std::string _settings;
  const Host _host;
  fintand_authenticator_host _table{};

  // Held across no call into the plugin or the caller.
  Mutex _mutex;
  std::condition_variable _idle;
  bool _started DANNAN_GUARDED_BY(_mutex) = false;
  // Null until started, and once stopping.
  const fintand_authenticator_plugin* _plugin DANNAN_GUARDED_BY(_mutex) = nullptr;
  // Checks being called in the plugin.
  unsigned _inside DANNAN_GUARDED_BY(_mutex) = 0;
  // Never reused, so a late answer cannot be taken for a newer request's.
  std::uint64_t _next DANNAN_GUARDED_BY(_mutex) = 1;
  std::map<std::uint64_t, Pending> _pending DANNAN_GUARDED_BY(_mutex);
};

PluginAuthenticator::PluginAuthenticator(fintand_authenticator_plugin_entry entry, std::string settings, Host host)
    : _core(std::make_shared<Core>(entry, std::move(settings), std::move(host))) {}

PluginAuthenticator::~PluginAuthenticator() { _core->stop(); }

std::string PluginAuthenticator::start() { return _core->start(); }

void PluginAuthenticator::stop() { _core->stop(); }

void PluginAuthenticator::authenticate(const Credentials& credentials, std::function<void(Identity)> done) {
  _core->authenticate(credentials, std::move(done));
}

}  // namespace fintan::server
