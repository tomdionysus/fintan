//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include "server/cluster.h"

// This node's standing as a test sets it: founded unless the test says otherwise.

namespace fintan::test {

struct FakeStanding final : server::ClusterState {
  server::Standing now{.founded = true};
  server::Standing standing() const override { return now; }
};

}  // namespace fintan::test
