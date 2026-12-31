//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "fintan/index/manifest.h"
#include "fintan/store/store.h"

// The library's leases as fintand gives them (design 9.1; ACTIVE, Decisions, "fintand's writes"): every name the
// library asks of an index, `fintan/{index}` for its record and `fintan/{index}/{shard}` for a shard's writer, is the
// lease of the index's owner, named by the index alone in the owners' scope. So the library writes an index on the node
// that orders its documents, where its changes arrive, and takes no lease of its own to wake it. The owner's lease is
// taken and let go by the document store; the library's release lets nothing go.

namespace fintan::server {

class OwnerLeases final : public store::Leases {
 public:
  // `owners`: the index owners' leases, each named by its index.
  explicit OwnerLeases(store::Leases& owners) : _owners(owners) {}

  // The owner's lease of the name's index: taken if it is free, as a write arriving here would take it; none while
  // another node owns the index, whose lease it is when the store names it. Throws std::invalid_argument for a name not of
  // the two shapes above.
  store::Acquired acquire(std::string_view name) override;
  bool stands(std::string_view name, const index::WriterLease& mine) override;
  // Checks the name and does nothing else.
  void release(std::string_view name, const index::WriterLease& mine) override;

  // The index a library lease name names. Throws std::invalid_argument as acquire does.
  static std::string index_of(std::string_view name);

 private:
  store::Leases& _owners;
};

}  // namespace fintan::server
