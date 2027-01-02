//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/segment/writer.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/analysis/analyser.h"
#include "fintan/query/trigram.h"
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

// A trigram as the three bytes of its term.
std::string trigram_term(std::uint32_t t) { return {static_cast<char>((t >> 16) & 0xFF), static_cast<char>((t >> 8) & 0xFF), static_cast<char>(t & 0xFF)}; }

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
      } else if (field.type == FieldType::kWildcard) {
        // The empty term marks the field held; then each trigram, once.
        terms[f][std::string()][number].frequency = 1;
        for (const std::uint32_t t : query::trigrams(std::get<std::string>(value))) terms[f][trigram_term(t)][number].frequency = 1;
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
  } else if (const auto* unsigned_long = std::get_if<std::uint64_t>(&value)) {
    out.varint(*unsigned_long);
  } else if (const auto* time = std::get_if<schema::Time>(&value)) {
    out.zigzag(time->milliseconds);
  } else {
    out.zigzag(std::get<std::int64_t>(value));
  }
}

bool scored(const schema::Field& field) { return field.type == FieldType::kText || field.type == FieldType::kKeyword; }

// A field with terms and postings: a scored one, or a wildcard field's trigrams.
bool indexed(const schema::Field& field) { return scored(field) || field.type == FieldType::kWildcard; }

// Everything a segment's bytes hold, by the schema's field numbers, before encoding: what the writer gathers from
// documents and a merge from segments.
struct Contents {
  std::vector<std::pair<std::string, std::uint64_t>> documents;             // id and version, in id order
  std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> norms;  // a text or keyword field's: values, length
  std::vector<std::vector<std::vector<double>>> numbers;                    // a number field's, ascending
  std::vector<std::vector<std::vector<std::int64_t>>> integers;             // a whole field's, ascending, schema::sortable
  std::vector<std::vector<std::pair<std::size_t, schema::Value>>> stored;   // per document, in its order
  Terms terms;

  explicit Contents(const schema::Schema& schema, std::size_t count)
      : norms(schema.fields().size()), numbers(norms.size()), integers(norms.size()), stored(count), terms(norms.size()) {
    const auto& fields = schema.fields();
    for (std::size_t f = 0; f < fields.size(); ++f) {
      if (scored(fields[f])) norms[f].resize(count);
      if (fields[f].type == FieldType::kNumber) numbers[f].resize(count);
      if (schema::whole(fields[f].type)) integers[f].resize(count);
    }
  }
};

Contents gather(const schema::Schema& schema, const std::map<std::string, schema::Document, std::less<>>& documents) {
  const auto& fields = schema.fields();
  Contents out(schema, documents.size());
  out.terms = invert(schema, documents);
  std::uint32_t d = 0;
  for (const auto& [id, document] : documents) {
    out.documents.emplace_back(id, document.version);
    for (const auto& [name, value] : document.values) {
      const std::size_t f = field_number(schema, name);
      const auto& field = fields[f];
      if (scored(field)) {
        out.norms[f][d].first += 1;
        out.norms[f][d].second += value_length(field, value);
      } else if (field.type == FieldType::kNumber) {
        out.numbers[f][d].push_back(std::get<double>(value));
      } else if (schema::whole(field.type)) {
        out.integers[f][d].push_back(schema::sortable(value));
      }
      if (field.stored) out.stored[d].emplace_back(f, value);
    }
    for (auto& numbers : out.numbers)
      if (!numbers.empty()) std::sort(numbers[d].begin(), numbers[d].end());
    for (auto& integers : out.integers)
      if (!integers.empty()) std::sort(integers[d].begin(), integers[d].end());
    d += 1;
  }
  return out;
}

std::string encode(const schema::Schema& schema, const Contents& contents) {
  const auto& fields = schema.fields();
  const Terms& terms = contents.terms;
  const std::size_t count = contents.documents.size();
  ByteWriter out;
  out.raw(kMagic);
  out.u16(kFileFormat);
  out.u32(schema.version());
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
    const bool token_length = field.analyser.max_token_length != analysis::kDefaultTokenLength;
    body.u8(static_cast<std::uint8_t>((field.stored ? 1 : 0) | (field.fold_keyword ? 2 : 0) | (field.analyser.fold ? 4 : 0) | (token_length ? 8 : 0)));
    body.u8(static_cast<std::uint8_t>(field.analyser.stemming));
    body.u8(field.analyser.edge_ngrams ? 1 : 0);
    if (field.analyser.edge_ngrams) {
      body.varint(field.analyser.edge_ngrams->min);
      body.varint(field.analyser.edge_ngrams->max);
    }
    if (token_length) body.varint(field.analyser.max_token_length);
  }
  section(body);

  body = ByteWriter();
  body.varint(count);
  std::string_view last;
  for (const auto& [id, version] : contents.documents) {
    const auto shared = static_cast<std::size_t>(std::mismatch(last.begin(), last.end(), id.begin(), id.end()).first - last.begin());
    body.varint(shared);
    body.bytes(std::string_view(id).substr(shared));
    body.varint(version);
    last = id;
  }
  section(body);

  body = ByteWriter();
  for (std::size_t f = 0; f < fields.size(); ++f) {
    if (!scored(fields[f])) continue;
    for (const auto& [values, length] : contents.norms[f]) {
      if (fields[f].type == FieldType::kText) body.varint(values);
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
      std::vector<std::set<std::uint32_t>> held(count);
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
    } else if (type == FieldType::kNumber) {
      for (const auto& numbers : contents.numbers[f]) {
        body.varint(numbers.size());
        for (const double number : numbers) body.f64(number);
      }
    } else if (schema::whole(type)) {
      // The first value as written (an unsigned long's unshifted), then each step up.
      for (const auto& integers : contents.integers[f]) {
        body.varint(integers.size());
        for (std::size_t i = 0; i < integers.size(); ++i) {
          if (i > 0)
            body.varint(static_cast<std::uint64_t>(integers[i]) - static_cast<std::uint64_t>(integers[i - 1]));
          else if (type == FieldType::kUnsignedLong)
            body.varint(schema::unsortable(integers[0]));
          else
            body.zigzag(integers[0]);
        }
      }
    }
  }
  section(body);

  body = ByteWriter();
  for (const auto& stored : contents.stored) {
    body.varint(stored.size());
    for (const auto& [f, value] : stored) {
      body.varint(f);
      write_value(body, value);
    }
  }
  section(body);

  body = ByteWriter();
  ByteWriter postings;
  for (std::size_t f = 0; f < fields.size(); ++f) {
    if (!indexed(fields[f])) continue;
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

}  // namespace

SegmentWriter::SegmentWriter(schema::Schema schema) : _schema(std::move(schema)) {}

void SegmentWriter::add(const schema::Document& document) {
  schema::validate(document, _schema);
  if (_documents.contains(document.id)) throw std::invalid_argument("document " + document.id + " is already in the segment");
  if (_documents.size() >= kMaxSegmentDocuments) throw std::invalid_argument("a segment holds at most " + std::to_string(kMaxSegmentDocuments) + " documents");
  _documents.emplace(document.id, document);
}

std::string SegmentWriter::finish() const { return encode(_schema, gather(_schema, _documents)); }

std::string merge(const schema::Schema& schema, const std::vector<MergeSource>& sources) {
  const auto& fields = schema.fields();
  // Every live document, by id: its source and its number there.
  std::map<std::string_view, std::pair<std::size_t, std::uint32_t>> live;
  for (std::size_t s = 0; s < sources.size(); ++s) {
    const Segment* segment = sources[s].segment;
    if (segment == nullptr) throw std::invalid_argument("merge: source " + std::to_string(s) + " has no segment");
    const auto& deleted = sources[s].deleted;
    if (!deleted.empty() && deleted.size() != segment->size())
      throw std::invalid_argument("merge: source " + std::to_string(s) + "'s bitmap is not of its documents");
    if (segment->schema_version() > schema.version()) throw std::invalid_argument("merge: source " + std::to_string(s) + " was written under a later schema");
    const auto& own = segment->fields();
    if (own.size() > fields.size() || !std::equal(own.begin(), own.end(), fields.begin()))
      throw std::invalid_argument("merge: source " + std::to_string(s) + "'s fields are not the schema's");
    for (std::uint32_t d = 0; d < segment->size(); ++d) {
      if (!deleted.empty() && deleted[d]) continue;
      if (!live.emplace(segment->id(d), std::pair{s, d}).second) throw std::invalid_argument("merge: document " + segment->id(d) + " is live twice");
      if (live.size() > kMaxSegmentDocuments) throw std::invalid_argument("a segment holds at most " + std::to_string(kMaxSegmentDocuments) + " documents");
    }
  }

  Contents out(schema, live.size());
  std::vector<std::vector<std::uint32_t>> renumber(sources.size());  // a source's document's number in the merge
  constexpr std::uint32_t kGone = std::numeric_limits<std::uint32_t>::max();
  for (std::size_t s = 0; s < sources.size(); ++s) renumber[s].assign(sources[s].segment->size(), kGone);
  std::uint32_t number = 0;
  for (const auto& [id, from] : live) {
    const auto& [s, d] = from;
    const Segment& segment = *sources[s].segment;
    renumber[s][d] = number;
    out.documents.emplace_back(id, segment.version(d));
    for (std::size_t f = 0; f < segment.fields().size(); ++f) {
      const auto type = fields[f].type;
      if (type == FieldType::kText)
        out.norms[f][number] = {segment.value_count(f, d), segment.length(f, d)};
      else if (type == FieldType::kKeyword)
        out.norms[f][number] = {0, segment.length(f, d)};
      else if (type == FieldType::kNumber)
        out.numbers[f][number] = segment.values(f, d);
      else if (schema::whole(type))
        out.integers[f][number] = segment.integers(f, d);
    }
    for (auto& [name, value] : segment.stored(d)) out.stored[number].emplace_back(field_number(schema, name), std::move(value));
    number += 1;
  }

  for (std::size_t s = 0; s < sources.size(); ++s) {
    const Segment& segment = *sources[s].segment;
    for (std::size_t f = 0; f < segment.fields().size(); ++f) {
      if (!indexed(fields[f])) continue;
      std::vector<std::string> held;
      segment.walk(f, "", [&](std::string_view term, std::uint32_t) {
        held.emplace_back(term);
        return true;
      });
      for (const auto& term : held) {
        for (auto& posting : segment.postings(f, term)) {
          const std::uint32_t to = renumber[s][posting.document];
          if (to == kGone) continue;
          out.terms[f][term][to] = Occurrence{posting.frequency, std::move(posting.positions), std::move(posting.offsets)};
        }
      }
    }
  }
  return encode(schema, out);
}

}  // namespace fintan::segment
