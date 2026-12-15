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

#include "server/api_request.h"

// A request and its answer as one node sends them to another (design 9.4). A request is the length of its head, four
// bytes with the greatest first; the head, JSON; then the body's bytes as they came. An answer is JSON.

namespace fintan::server {

std::vector<std::uint8_t> encode_request(const ApiRequest& request);
// The request, marked as forwarded; none for bytes that are not one.
std::optional<ApiRequest> decode_request(std::span<const std::uint8_t> bytes);

std::vector<std::uint8_t> encode_reply(const ApiReply& reply);
// None for bytes that are not an answer.
std::optional<ApiReply> decode_reply(std::span<const std::uint8_t> bytes);

}  // namespace fintan::server
