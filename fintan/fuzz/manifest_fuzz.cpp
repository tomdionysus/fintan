//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

// The manifest and delete bitmap decoders (fintan/index/manifest.h): bytes from a store, untrusted. Each decoder may
// throw only FormatError; what it decodes encodes again without a refusal and decodes back to the same value. Three
// targets: manifest bytes as given, which reach the framing and the checksum; manifest bytes sealed with a checksum
// computed for them, which reach every field past it; and a delete bitmap sealed likewise, its expected document
// count taken from the input's first two bytes.

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "dannan/fuzz/fuzz.h"
#include "fintan/index/manifest.h"
#include "fintan/segment/encoding.h"

namespace fintan::fuzz {
namespace {

using dannan::fuzz::Registration;
using dannan::net::Bytes;
using index::Manifest;
using index::SegmentEntry;
using index::WriterLease;
using segment::FormatError;

constexpr std::size_t kChecksum = 4;
constexpr std::size_t kHeader = 6;  // the magic and the format

Bytes to_bytes(std::string_view text) { return Bytes(text.begin(), text.end()); }

std::string sealed(std::string bytes) {
  segment::ByteWriter seal;
  seal.u32(segment::crc32c(bytes));
  return bytes + seal.take();
}

std::vector<std::string> sample_manifests() {
  Manifest empty;
  empty.lease = WriterLease{"node-a", 1, 1000};
  Manifest full;
  full.lease = WriterLease{std::string("\x01\xab\x00", 3), 9, -5};
  full.schema_version = 3;
  full.generation = 41;
  full.cursor = "modseq:1234";
  full.segments.push_back(SegmentEntry{{"seg-1"}, "", 4, 0, {{4, 30}, {0, 0}, {2, 2}}});
  full.segments.push_back(SegmentEntry{{"seg-2a", "seg-2b"}, "del-2", 10, 3, {{9, 70}, {10, 10}, {1, 1}}});
  return {index::encode(empty), index::encode(full)};
}

void decode_manifest(std::string_view bytes) {
  try {
    const auto manifest = index::decode(bytes);
    if (index::decode(index::encode(manifest)) != manifest) __builtin_trap();
  } catch (const FormatError&) {
  }
}

const Registration raw(
    "manifest", [](std::span<const std::uint8_t> data) { decode_manifest(std::string_view(reinterpret_cast<const char*>(data.data()), data.size())); },
    [] {
      std::vector<Bytes> out;
      for (const auto& bytes : sample_manifests()) out.push_back(to_bytes(bytes));
      return out;
    });

const Registration manifest_sealed(
    "manifest_sealed", [](std::span<const std::uint8_t> data) { decode_manifest(sealed(std::string(data.begin(), data.end()))); },
    [] {
      std::vector<Bytes> out;
      for (const auto& bytes : sample_manifests()) out.push_back(to_bytes(std::string_view(bytes).substr(0, bytes.size() - kChecksum)));
      return out;
    });

// The input: two bytes of the document count expected, little-endian, then the bitmap past its magic and format.
const Registration deletes_sealed(
    "deletes_sealed",
    [](std::span<const std::uint8_t> data) {
      if (data.size() < 2) return;
      const auto documents = static_cast<std::uint32_t>(data[0] | (data[1] << 8));
      const auto bytes = sealed(std::string("FNTD\x01\x00", kHeader) + std::string(data.begin() + 2, data.end()));
      try {
        const auto deleted = index::decode_deletes(bytes, documents);
        if (index::decode_deletes(index::encode_deletes(deleted), documents) != deleted) __builtin_trap();
      } catch (const FormatError&) {
      }
    },
    [] {
      std::vector<Bytes> out;
      for (const std::uint32_t documents : {0u, 3u, 13u, 64u}) {
        std::vector<bool> deleted(documents);
        for (std::uint32_t i = 0; i < documents; i += 3) deleted[i] = true;
        const auto bytes = index::encode_deletes(deleted);
        std::string input{static_cast<char>(documents & 0xff), static_cast<char>(documents >> 8)};
        input += bytes.substr(kHeader, bytes.size() - kHeader - kChecksum);
        out.push_back(to_bytes(input));
      }
      return out;
    });

}  // namespace
}  // namespace fintan::fuzz
