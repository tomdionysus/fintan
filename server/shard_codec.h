//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "server/shard_nodes.h"

// The scattered search's messages as bytes (server/shard_nodes.h): a version, then the value's parts in order, its
// numbers to the bit, as scores and cursors must be. Bytes that are not a message of this version decode to none.

namespace fintan::server {

std::vector<std::uint8_t> encode(const GatherAsk& ask);
std::vector<std::uint8_t> encode(const GatherAnswer& answer);
std::vector<std::uint8_t> encode(const ShareAsk& ask);
std::vector<std::uint8_t> encode(const ShareAnswer& answer);

std::optional<GatherAsk> decode_gather_ask(std::span<const std::uint8_t> bytes);
std::optional<GatherAnswer> decode_gather_answer(std::span<const std::uint8_t> bytes);
std::optional<ShareAsk> decode_share_ask(std::span<const std::uint8_t> bytes);
std::optional<ShareAnswer> decode_share_answer(std::span<const std::uint8_t> bytes);

}  // namespace fintan::server
