//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/segment/writer.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

#include "fintan/analysis/analyser.h"
#include "fintan/segment/encoding.h"
#include "fintan/segment/segment.h"

namespace fintan::segment {
namespace {

using schema::FieldType;

std::size_t field_number(const schema::Schema& schema, std::string_view name) {
  const auto& fields = schema.fields();
  for (std::size_t i = 0; i < fields.size(); ++i)
    if (fields[i].name == name) return i;
  throw std::logic_error("segment: a validated document names a field its schema lacks");
}

// A text or keyword value's length: the positions holding a term, or one for a keyword.
std::uint32_t value_length(const schema::Field& field, const schema::Value& value) {
  if (field.type == FieldType::kKeyword) return 1;
  std::set<std::uint32_t> positions;
  for (const auto& token : analysis::analyse(std::get<std::string>(value), field.analyser)) positions.insert(token.position);
  return static_cast<std::uint32_t>(positions.size());
}

void write_value(ByteWriter& out, const schema::Value& value) {
  if (const auto* text = std::get_if<std::string>(&value)) {
    out.bytes(*text);
  } else if (const auto* number = std::get_if<double>(&value)) {
    out.f64(*number);
  } else {
    out.zigzag(std::get<schema::Time>(value).milliseconds);
  }
}

}  // namespace

SegmentWriter::SegmentWriter(schema::Schema schema) : _schema(std::move(schema)) {}

void SegmentWriter::add(const schema::Document& document) {
  schema::validate(document, _schema);
  if (_documents.contains(document.id)) throw std::invalid_argument("document " + document.id + " is already in the segment");
  if (_documents.size() >= kMaxSegmentDocuments) throw std::invalid_argument("a segment holds at most " + std::to_string(kMaxSegmentDocuments) + " documents");
  _documents.emplace(document.id, document);
}

std::string SegmentWriter::finish() const {
  const auto& fields = _schema.fields();
  ByteWriter out;
  out.raw(kMagic);
  out.u16(kFormat);
  out.u32(_schema.version());
  std::vector<std::pair<std::size_t, std::size_t>> sections;  // offset, length, in kind order
  const auto section = [&](const ByteWriter& body) {
    sections.emplace_back(out.size(), body.size());
    out.raw(body.out());
  };

  ByteWriter body;
  body.varint(fields.size());
  for (const auto& field : fields) {
    body.bytes(field.name);
    body.u8(static_cast<std::uint8_t>(field.type));
    body.u8(static_cast<std::uint8_t>((field.stored ? 1 : 0) | (field.fold_keyword ? 2 : 0) | (field.analyser.fold ? 4 : 0)));
    body.u8(static_cast<std::uint8_t>(field.analyser.stemming));
    body.u8(field.analyser.edge_ngrams ? 1 : 0);
    if (field.analyser.edge_ngrams) {
      body.varint(field.analyser.edge_ngrams->min);
      body.varint(field.analyser.edge_ngrams->max);
    }
  }
  section(body);

  body = ByteWriter();
  body.varint(_documents.size());
  std::string_view last;
  for (const auto& [id, document] : _documents) {
    const auto shared = static_cast<std::size_t>(std::mismatch(last.begin(), last.end(), id.begin(), id.end()).first - last.begin());
    body.varint(shared);
    body.bytes(std::string_view(id).substr(shared));
    body.varint(document.version);
    last = id;
  }
  section(body);

  body = ByteWriter();
  for (std::size_t f = 0; f < fields.size(); ++f) {
    if (fields[f].type != FieldType::kText && fields[f].type != FieldType::kKeyword) continue;
    for (const auto& [id, document] : _documents) {
      std::uint32_t length = 0;
      for (const auto& [name, value] : document.values)
        if (name == fields[f].name) length += value_length(fields[f], value);
      body.varint(length);
    }
  }
  section(body);

  body = ByteWriter();
  for (std::size_t f = 0; f < fields.size(); ++f) {
    const auto type = fields[f].type;
    if (type != FieldType::kNumber && type != FieldType::kTime) continue;
    for (const auto& [id, document] : _documents) {
      std::vector<double> numbers;
      std::vector<std::int64_t> times;
      for (const auto& [name, value] : document.values) {
        if (name != fields[f].name) continue;
        if (type == FieldType::kNumber)
          numbers.push_back(std::get<double>(value));
        else
          times.push_back(std::get<schema::Time>(value).milliseconds);
      }
      std::sort(numbers.begin(), numbers.end());
      std::sort(times.begin(), times.end());
      body.varint(numbers.size() + times.size());
      for (const double number : numbers) body.f64(number);
      for (std::size_t i = 0; i < times.size(); ++i) {
        if (i == 0)
          body.zigzag(times[0]);
        else
          body.varint(static_cast<std::uint64_t>(times[i]) - static_cast<std::uint64_t>(times[i - 1]));
      }
    }
  }
  section(body);

  body = ByteWriter();
  for (const auto& [id, document] : _documents) {
    std::vector<std::pair<std::size_t, const schema::Value*>> stored;
    for (const auto& [name, value] : document.values) {
      const std::size_t f = field_number(_schema, name);
      if (fields[f].stored) stored.emplace_back(f, &value);
    }
    body.varint(stored.size());
    for (const auto& [f, value] : stored) {
      body.varint(f);
      write_value(body, *value);
    }
  }
  section(body);

  const std::size_t directory = out.size();
  out.varint(sections.size());
  for (std::size_t i = 0; i < sections.size(); ++i) {
    out.u8(static_cast<std::uint8_t>(i + 1));
    out.varint(sections[i].first);
    out.varint(sections[i].second);
  }
  out.u64(directory);
  out.u32(crc32c(out.out()));
  out.raw(kMagic);
  return out.take();
}

}  // namespace fintan::segment
