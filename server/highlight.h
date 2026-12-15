//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "fintan/query/query.h"
#include "fintan/schema/schema.h"
#include "server/mapping.h"

// Highlighting, a search's "highlight": the fragments of a hit's fields that its query matches, the matches between
// tags. The fragments are an engine's (Highlighter), Elasticsearch's highlighter "type"; the engines are compiled in,
// built by the root and handed to the API by name. What to mark is worked out once for a search, from its query
// (highlight_marks), and is the same for every engine.

namespace fintan::server {

// The longest value highlighted, in UTF-16 units as Elasticsearch counts (its index.highlight.max_analyzed_offset).
inline constexpr std::size_t kMaxAnalyzedOffset = 1000000;

enum class Fragmenter { kSpan, kSimple };

struct HighlightOptions {
  std::string pre_tag = "<em>";
  std::string post_tag = "</em>";
  std::size_t fragment_size = 100;      // in UTF-16 units
  std::size_t number_of_fragments = 5;  // 0: each matching value whole
  std::size_t no_match_size = 0;        // how much of the first value to give when nothing matches; 0 for nothing
  bool by_score = false;                // order "score": the best first across a field's values
  bool html = false;                    // the encoder: the text escaped for HTML, the tags as given
  Fragmenter fragmenter = Fragmenter::kSpan;
};

// Words marked only where they stand together, each at its position from the first; with `prefix`, the last stands for
// any word it begins.
struct MarkedPhrase {
  std::vector<std::uint32_t> positions;
  std::vector<std::string> words;
  bool prefix = false;
};

// What a query marks in a field: its terms, as the field's analyser gives them.
struct HighlightMarks {
  std::set<std::string, std::less<>> terms;
  std::vector<std::function<bool(std::string_view)>> patterns;  // whether a term is marked
  std::vector<MarkedPhrase> phrases;
};

struct HighlightField {
  std::string name;                           // as asked and as answered
  std::string source;                         // the dotted path of its values: a multi-field's parent's
  std::string type;                           // the engine; empty for the default
  schema::Field field;                        // how its values are analysed
  std::optional<std::uint64_t> ignore_above;  // longer values, in code points, are not indexed and not highlighted
  HighlightOptions options;
  HighlightMarks marks;
};

// One engine. An interface since engines are added beside the plain one (unified, fvh); it holds nothing of a search.
class Highlighter {
 public:
  virtual ~Highlighter() = default;

  // A field's fragments in the order answered, none when nothing matches and no_match_size is 0.
  virtual std::vector<std::string> fragments(const std::vector<std::string>& values, const HighlightField& field) const = 0;
};

// The engines built, by the type that names them, and the one a request naming none is given.
struct Highlighters {
  std::map<std::string, const Highlighter*, std::less<>> engines;
  std::string fallback;
};

// The engine for a type, or the default's for an empty one; throws EsError (illegal_argument_exception) for one not built.
const Highlighter& highlighter(const Highlighters& highlighters, const std::string& type, const std::string& field);

// What the query marks in the field `name`, or, with none, in any field (require_field_match false): every clause but
// must_not, on text and keyword fields. A clause's terms are analysed and folded by the field the clause names.
HighlightMarks highlight_marks(const query::Query& query, const Mapping& mapping, std::optional<std::string_view> name);

// The length of well-formed UTF-8 in UTF-16 units.
std::size_t utf16_length(std::string_view text);

}  // namespace fintan::server
