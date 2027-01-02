//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "fintan/store/store.h"

// The cluster's UUID, the root answer's `cluster_uuid` (ACTIVE, Decisions): one for the cluster's life, as
// Elasticsearch keeps one, so not Dannan's cluster id, which a key rotation changes. It is the register kClusterRegister
// in the index space, which no index record, name's count or manifest key is (fintan/index/indexes.h). The first node to
// find it missing makes it, under the owners' lease kClusterLease, which no index's owner lease is (an index name never
// starts with '_'); every node reads it.

namespace fintan::server {

inline constexpr std::string_view kClusterRegister = "/cluster";
inline constexpr std::string_view kClusterLease = "_cluster";

// The cluster's UUID: the register's, or `new_uuid`'s written there when the register holds none, under the lease and
// let go after. None while another node holds the lease, making it: ask again. Throws what the store throws.
std::optional<std::string> cluster_uuid(store::Registers& registers, store::Leases& owners, const std::function<std::string()>& new_uuid);

// A UUID as Elasticsearch makes one from 16 random bytes: the version 4 and variant bits set, base64url unpadded, 22
// characters.
std::string uuid_from(std::array<std::uint8_t, 16> bytes);

}  // namespace fintan::server
