//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see
// <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/cluster_uuid.h"

#include <exception>
#include <span>

#include "dannan/encoding/base.h"

namespace fintan::server {

std::optional<std::string> cluster_uuid(store::Registers& registers, store::Leases& owners, const std::function<std::string()>& new_uuid) {
  if (auto standing = registers.read(kClusterRegister)) return standing;
  const auto lease = owners.acquire(kClusterLease).mine;
  if (!lease) return std::nullopt;
  try {
    // Read again under the lease: another node may have made it, and let the lease go, since the first read.
    auto standing = registers.read(kClusterRegister);
    if (!standing) {
      standing = new_uuid();
      registers.commit({store::RegisterOp::put(std::string(kClusterRegister), *standing, {})});
    }
    owners.release(kClusterLease, *lease);
    return standing;
  } catch (...) {
    owners.release(kClusterLease, *lease);
    throw;
  }
}

std::string uuid_from(std::array<std::uint8_t, 16> bytes) {
  bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0f) | 0x40);  // version 4
  bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3f) | 0x80);  // the variant of RFC 4122
  return dannan::encoding::base64url(std::span<const std::uint8_t>(bytes));
}

}  // namespace fintan::server
