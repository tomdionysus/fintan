//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/store/dagda_store.h"

#include <algorithm>
#include <future>
#include <span>
#include <stdexcept>

#include "dannan/encoding/base.h"
#include "fintan/store/at_once.h"

namespace fintan::store {
namespace {

std::span<const uint8_t> as_bytes(std::string_view text) { return {reinterpret_cast<const uint8_t*>(text.data()), text.size()}; }

std::string as_string(const std::vector<uint8_t>& bytes) { return {bytes.begin(), bytes.end()}; }

// An object id from its sixty-four hex digits; none for anything else.
std::optional<dagda::store::ObjectId> parse_id(std::string_view text) {
  dagda::store::ObjectId id;
  if (text.size() != id.bytes.size() * 2) return std::nullopt;
  const auto decoded = dannan::encoding::unhex(text);
  if (!decoded || decoded->size() != id.bytes.size()) return std::nullopt;
  std::copy(decoded->begin(), decoded->end(), id.bytes.begin());
  return id;
}

// How long past its deadline a write's completion is waited for, as Dagda's blocking forms wait.
constexpr auto kOverdue = std::chrono::seconds(5);

// Runs one of Dagda's blocking calls: past its deadline Dagda throws std::runtime_error, and that is the store not
// answering. A caller's mistake (std::invalid_argument, a logic_error) passes through.
template <class Call>
auto answered(const char* what, Call call) -> decltype(call()) {
  try {
    return call();
  } catch (const Unavailable&) {
    throw;
  } catch (const std::runtime_error& e) {
    throw Unavailable(std::string(what) + ": " + e.what());
  }
}

std::string put_as(const dagda::store::WriteEvidence& evidence) {
  if (!evidence.met) throw Unavailable("put: the write was not acknowledged at its level");
  return dagda::store::to_string(evidence.id);
}

}  // namespace

index::WriterLease to_writer_lease(const dagda::lease::Lease& lease) {
  return {std::string(lease.holder.bytes.begin(), lease.holder.bytes.end()), lease.epoch, static_cast<std::int64_t>(lease.since_unix_ms)};
}

std::optional<dagda::lease::Lease> to_dagda_lease(const index::WriterLease& lease) {
  dagda::lease::Lease out;
  if (lease.holder.size() != out.holder.bytes.size() || lease.since_unix_ms < 0) return std::nullopt;
  std::copy(lease.holder.begin(), lease.holder.end(), out.holder.bytes.begin());
  out.epoch = lease.epoch;
  out.since_unix_ms = static_cast<uint64_t>(lease.since_unix_ms);
  return out;
}

// Objects.

namespace {

// Every object, a segment or a document's source, is put at `persisted`: on the disk that took it before the put returns,
// Dagda paying the copies owed afterwards (design 2 and 4; Tom, 2027-01-01). A segment is derived and can be rebuilt from
// the change log; a source goes with its node if that node is lost for good before its copies are paid, which is the level.
// It is named here, never left to Dagda's default, which is `replicated`.
dagda::store::WriteOptions persisted() {
  dagda::store::WriteOptions out;
  out.ack_level = dagda::store::Durability::persisted;
  return out;
}

}  // namespace

DagdaObjects::DagdaObjects(dagda::Context& dagda, std::chrono::milliseconds deadline, std::size_t max_bytes, boost::asio::any_io_executor executor)
    : _dagda(dagda), _deadline(deadline), _max_bytes(max_bytes), _executor(std::move(executor)) {}

void DagdaObjects::check_size(std::string_view bytes) const {
  if (bytes.size() > _max_bytes) throw std::invalid_argument("an object of " + std::to_string(bytes.size()) + " bytes is past the store's bound");
}

std::string DagdaObjects::put(std::string_view bytes) {
  check_size(bytes);
  return put_as(answered("put", [&] { return _dagda.objects().write(as_bytes(bytes), persisted(), _deadline); }));
}

std::vector<Put> DagdaObjects::put_many(const std::vector<std::string_view>& objects) {
  using Evidence = dagda::store::WriteEvidence;
  std::vector<Put> out(objects.size());
  std::vector<std::future<Evidence>> under_way(objects.size());
  const auto start = [&](std::size_t at) -> std::exception_ptr {
    try {
      check_size(objects[at]);
      const auto bytes = as_bytes(objects[at]);
      // Held by the completion, which may come after its wait was given up.
      const auto done = std::make_shared<std::promise<Evidence>>();
      auto answer = done->get_future();
      answered("put", [&] {
        _dagda.objects().write(dagda::store::Bytes(bytes.begin(), bytes.end()), persisted(), _deadline, _executor,
                               [done](Evidence evidence) { done->set_value(std::move(evidence)); });
      });
      under_way[at] = std::move(answer);
    } catch (const std::exception&) {
      out[at].failed = std::current_exception();
    }
    return nullptr;
  };
  const auto finish = [&](std::size_t at) -> std::exception_ptr {
    if (!under_way[at].valid()) return nullptr;
    try {
      if (under_way[at].wait_for(_deadline + kOverdue) != std::future_status::ready) throw Unavailable("put: no answer past its deadline");
      out[at].id = put_as(under_way[at].get());
    } catch (const std::exception&) {
      out[at].failed = std::current_exception();
    }
    return nullptr;
  };
  // Every put is tried: each is its own edit's answer, and one failing fails only that edit.
  at_once(objects.size(), kPutsAtOnce, false, start, finish);
  return out;
}

namespace {

std::optional<std::string> got(const dagda::store::ReadResult& result) {
  switch (result.end) {
    case dagda::store::ReadEnd::served:
      return as_string(result.object->bytes);
    case dagda::store::ReadEnd::not_found:
      return std::nullopt;
    default:
      throw Unavailable("get: the object could not be read now");
  }
}

}  // namespace

std::optional<std::string> DagdaObjects::get(std::string_view id) {
  const auto parsed = parse_id(id);
  if (!parsed) return std::nullopt;
  return got(answered("get", [&] { return _dagda.objects().read(*parsed, {}, _deadline); }));
}

std::vector<std::optional<std::string>> DagdaObjects::get_many(const std::vector<std::string_view>& ids) {
  using Result = dagda::store::ReadResult;
  std::vector<std::optional<std::string>> out(ids.size());
  std::vector<std::future<Result>> under_way(ids.size());
  const auto start = [&](std::size_t at) -> std::exception_ptr {
    const auto parsed = parse_id(ids[at]);
    if (!parsed) return nullptr;  // no object's id: none
    try {
      // Held by the completion, which may come after its wait was given up.
      const auto done = std::make_shared<std::promise<Result>>();
      auto answer = done->get_future();
      answered("get", [&] { _dagda.objects().read(*parsed, {}, _deadline, _executor, [done](Result result) { done->set_value(std::move(result)); }); });
      under_way[at] = std::move(answer);
      return nullptr;
    } catch (const std::exception&) {
      return std::current_exception();
    }
  };
  const auto finish = [&](std::size_t at) -> std::exception_ptr {
    if (!under_way[at].valid()) return nullptr;
    try {
      if (under_way[at].wait_for(_deadline + kOverdue) != std::future_status::ready) throw Unavailable("get: no answer past its deadline");
      out[at] = got(under_way[at].get());
      return nullptr;
    } catch (const std::exception&) {
      return std::current_exception();
    }
  };
  // The page fails with its first failure: nothing more is started once one is seen, so it costs one deadline.
  const auto end = at_once(ids.size(), kGetsAtOnce, true, start, finish);
  if (end.first) std::rethrow_exception(end.first);
  return out;
}

// Registers.

DagdaRegisters::DagdaRegisters(dagda::Context& dagda, dagda::heads::SpaceId space, std::chrono::milliseconds deadline, boost::asio::any_io_executor executor)
    : _dagda(dagda), _space(space), _deadline(deadline), _executor(std::move(executor)) {}

DagdaRegisters::~DagdaRegisters() {
  std::vector<std::size_t> tokens;
  {
    dannan::contract::Lock lock(_mutex);
    for (const auto& entry : _watches) tokens.push_back(entry.first);
  }
  for (const auto token : tokens) unwatch(token);
}

void DagdaRegisters::commit(std::vector<RegisterOp> ops) {
  std::vector<dagda::heads::RegisterOp> converted;
  converted.reserve(ops.size());
  for (auto& op : ops) {
    if (op.kind == RegisterOp::Kind::remove) {
      converted.push_back(dagda::heads::RegisterOp::remove(std::move(op.key)));
      continue;
    }
    std::vector<dagda::store::ObjectId> refs;
    refs.reserve(op.refs.size());
    for (const auto& ref : op.refs) {
      const auto id = parse_id(ref);
      if (!id) throw std::invalid_argument("a register names \"" + ref + "\", which is no object id");
      refs.push_back(*id);
    }
    const auto value = as_bytes(op.value);
    converted.push_back(dagda::heads::RegisterOp::put(std::move(op.key), dagda::store::Bytes(value.begin(), value.end()), std::move(refs)));
  }
  const auto evidence = answered("commit", [&] { return _dagda.registers().commit(_space, std::move(converted), _deadline); });
  if (!evidence.mutation.finished) throw Unavailable("commit: " + evidence.mutation.why);
}

std::optional<std::string> DagdaRegisters::read(std::string_view key) {
  const auto get = [&] { return answered("read", [&] { return _dagda.registers().get(_space, std::string(key), _deadline); }); };
  decode();
  const auto found = get();
  if (!found.finished) throw Unavailable("read: " + found.why);
  if (!found.value) return std::nullopt;
  return as_string(found.value->value);
}

std::vector<std::pair<std::string, std::string>> DagdaRegisters::list(std::string_view prefix) {
  decode();
  return listed(prefix);
}

std::vector<std::vector<std::pair<std::string, std::string>>> DagdaRegisters::list_many(const std::vector<std::string>& prefixes) {
  std::vector<std::vector<std::pair<std::string, std::string>>> out;
  out.reserve(prefixes.size());
  if (!prefixes.empty()) decode();
  for (const auto& prefix : prefixes) out.push_back(listed(prefix));
  return out;
}

std::vector<std::pair<std::string, std::string>> DagdaRegisters::listed(std::string_view prefix) {
  constexpr std::size_t kPage = 1024;
  std::vector<std::pair<std::string, std::string>> out;
  dannan::sched::Cursor<std::string> from;
  for (;;) {
    const auto page = answered("list", [&] { return _dagda.registers().list(_space, std::string(prefix), from, kPage, _deadline); });
    if (!page.finished) throw Unavailable("list: " + page.why);
    for (const auto& [key, value] : page.page.items) out.emplace_back(key, as_string(value.value));
    if (page.page.complete()) return out;
    if (page.page.stopped != dannan::sched::Stop::budget) throw Unavailable("list: the walk stopped before the prefix ended");
    from = page.page.next;
  }
}

bool DagdaRegisters::decode() {
  const auto head = answered("read", [&] { return _dagda.heads().read(_space, dagda::HeadRead::converged, _deadline); });
  return head.finished && head.view.has_value();
}

std::size_t DagdaRegisters::watch(std::function<void()> notice) {
  auto watch = std::make_shared<Watch>();
  {
    dannan::contract::Lock lock(watch->mutex);
    watch->notice = std::move(notice);
  }
  const auto placed = _dagda.heads().watch(_space, _executor, [watch](dagda::heads::HeadMoved) {
    dannan::contract::Lock lock(watch->mutex);
    if (watch->notice) watch->notice();
  });
  if (!placed.watching) throw Unavailable("watch: " + placed.why);
  dannan::contract::Lock lock(_mutex);
  _watches[placed.token] = std::move(watch);
  return placed.token;
}

void DagdaRegisters::unwatch(std::size_t token) {
  std::shared_ptr<Watch> watch;
  {
    dannan::contract::Lock lock(_mutex);
    const auto found = _watches.find(token);
    if (found == _watches.end()) return;
    watch = std::move(found->second);
    _watches.erase(found);
  }
  _dagda.heads().unwatch(_space, token);
  // A notice already posted finds nothing to call: none reaches the caller once this returns.
  dannan::contract::Lock lock(watch->mutex);
  watch->notice = nullptr;
}

// Leases.

DagdaLeases::DagdaLeases(dagda::Context& dagda, std::string scope, std::chrono::milliseconds deadline, std::chrono::milliseconds absence)
    : _dagda(dagda), _scope(std::move(scope)), _deadline(deadline), _absence(absence) {
  if (absence <= std::chrono::milliseconds::zero()) throw std::invalid_argument("a lease absence window that is not positive");
}

Acquired DagdaLeases::acquire(std::string_view name) {
  using Outcome = dagda::lease::Acquisition::Outcome;
  const auto acquired = answered("acquire", [&] { return _dagda.leases().acquire(_scope, std::string(name), _deadline, 0, _absence); });
  switch (acquired.outcome) {
    case Outcome::held:
    case Outcome::taken:
      if (!acquired.lease) throw Unavailable("acquire: held, with no record");
      return {to_writer_lease(*acquired.lease), std::nullopt};
    // Dagda 0.8.6: held elsewhere, the record names its holder; lost, the record that stood at the majority's join,
    // which names it unless none stood. Waiting, the holder is gone and its window not over: nobody to name.
    case Outcome::held_elsewhere:
    case Outcome::lost:
      if (acquired.lease) return {std::nullopt, to_writer_lease(*acquired.lease)};
      return {};
    case Outcome::waiting:
      return {};
    case Outcome::failed:
      break;
  }
  throw Unavailable("acquire: " + acquired.why);
}

bool DagdaLeases::stands(std::string_view name, const index::WriterLease& mine) {
  const auto lease = to_dagda_lease(mine);
  if (!lease) return false;
  // Dagda's keeper lets any lease of this node's stand while the node holds the record; a writer's lease stands only
  // while no later one, this node's own included, stands over it.
  const auto standing = _dagda.leases().standing(_scope, std::string(name), *lease);
  return standing.holds && !(standing.current && index::stands_over(to_writer_lease(*standing.current), mine));
}

void DagdaLeases::release(std::string_view name, const index::WriterLease& mine) {
  const auto lease = to_dagda_lease(mine);
  if (!lease || !stands(name, mine)) return;
  const auto released = answered("release", [&] { return _dagda.leases().release(_scope, std::string(name), *lease, _deadline); });
  // Refused because it no longer stands is nothing; still standing, the write did not happen.
  if (!released.released && stands(name, mine)) throw Unavailable("release: " + released.why);
}

}  // namespace fintan::store
