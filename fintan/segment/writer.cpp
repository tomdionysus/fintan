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

// A term in one document: how often, at which positions, and where (each as an offset).
struct Occurrence {
  std::uint32_t frequency = 0;
  std::vector<std::uint32_t> positions;
  std::vector<Offset> offsets;
};

// By field number, each text and keyword field's terms, then the documents (by number) holding each.
using Terms = std::vector<std::map<std::string, std::map<std::uint32_t, Occurrence>>>;

Terms invert(const schema::Schema& schema, const std::map<std::string, schema::Document, std::less<>>& documents) {
  const auto& fields = schema.fields();
  Terms terms(fields.size());
  std::uint32_t number = 0;
  for (const auto& [id, document] : documents) {
    std::map<std::size_t, std::uint32_t> base, value_number;
    for (const auto& [name, value] : document.values) {
      const std::size_t f = field_number(schema, name);
      const auto& field = fields[f];
      if (field.type == FieldType::kKeyword) {
        terms[f][analysis::analyse_keyword(std::get<std::string>(value), field.fold_keyword)][number].frequency += 1;
      } else if (field.type == FieldType::kText) {
        auto& next = base[f];
        const std::uint32_t this_value = value_number[f]++;
        std::uint32_t last = next;
        for (const auto& token : analysis::analyse(std::get<std::string>(value), field.analyser)) {
          last = next + token.position;
          auto& occurrence = terms[f][token.term][number];
          occurrence.frequency += 1;
          occurrence.positions.push_back(last);
          if (field.stored) occurrence.offsets.push_back({this_value, static_cast<std::uint32_t>(token.begin), static_cast<std::uint32_t>(token.end)});
        }
        next = last + kValueGap;
      }
    }
    number += 1;
  }
  return terms;
}

void write_postings(ByteWriter& out, const schema::Field& field, const std::map<std::uint32_t, Occurrence>& holding) {
  std::uint32_t last = 0;
  bool first = true;
  for (const auto& [document, occurrence] : holding) {
    out.varint(first ? document : document - last);
    out.varint(occurrence.frequency);
    if (field.type == FieldType::kText) {
      for (std::size_t i = 0; i < occurrence.positions.size(); ++i)
        out.varint(i == 0 ? occurrence.positions[0] : occurrence.positions[i] - occurrence.positions[i - 1]);
      for (const auto& offset : occurrence.offsets) {
        out.varint(offset.value);
        out.varint(offset.begin);
        out.varint(offset.end - offset.begin);
      }
    }
    last = document;
    first = false;
  }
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
  const Terms terms = invert(_schema, _documents);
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
      std::uint32_t count = 0, length = 0;
      for (const auto& [name, value] : document.values) {
        if (name != fields[f].name) continue;
        count += 1;
        length += value_length(fields[f], value);
      }
      if (fields[f].type == FieldType::kText) body.varint(count);
      body.varint(length);
    }
  }
  section(body);

  body = ByteWriter();
  for (std::size_t f = 0; f < fields.size(); ++f) {
    const auto type = fields[f].type;
    if (type == FieldType::kKeyword) {
      std::map<std::string_view, std::uint32_t> ordinal;
      for (const auto& [term, holding] : terms[f]) ordinal.emplace(term, static_cast<std::uint32_t>(ordinal.size()));
      std::vector<std::set<std::uint32_t>> held(_documents.size());
      for (const auto& [term, holding] : terms[f])
        for (const auto& [document, occurrence] : holding) held[document].insert(ordinal.at(term));
      for (const auto& ordinals : held) {
        body.varint(ordinals.size());
        std::uint32_t previous = 0;
        for (const std::uint32_t o : ordinals) {
          body.varint(o == *ordinals.begin() ? o : o - previous);
          previous = o;
        }
      }
      continue;
    }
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

  body = ByteWriter();
  ByteWriter postings;
  for (std::size_t f = 0; f < fields.size(); ++f) {
    if (fields[f].type != FieldType::kText && fields[f].type != FieldType::kKeyword) continue;
    body.varint(terms[f].size());
    ByteWriter block;
    std::string_view last_term;
    std::size_t in_block = 0;
    for (const auto& [term, holding] : terms[f]) {
      const std::string_view previous = in_block == 0 ? std::string_view() : last_term;
      const auto shared = static_cast<std::size_t>(std::mismatch(previous.begin(), previous.end(), term.begin(), term.end()).first - previous.begin());
      block.varint(shared);
      block.bytes(std::string_view(term).substr(shared));
      block.varint(holding.size());
      ByteWriter these;
      write_postings(these, fields[f], holding);
      block.varint(these.size());
      postings.raw(these.out());
      last_term = term;
      if (++in_block == kBlockTerms) {
        body.bytes(block.out());
        block = ByteWriter();
        in_block = 0;
      }
    }
    if (in_block > 0) body.bytes(block.out());
  }
  section(body);
  section(postings);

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
