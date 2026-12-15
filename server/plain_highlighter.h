//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <string>
#include <vector>

#include "server/highlight.h"

// The plain highlighter, after Lucene's Highlighter as Elasticsearch's "plain" type uses it: each value is analysed
// again by its field's analyser and cut into fragments of about fragment_size, a cut falling before the word that
// reaches the next multiple of it (the space before a word therefore begins the fragment). A fragment scores the number
// of different terms marked in it. Each value gives its best fragments first, the earlier first of equals; the values
// follow in order, or, by score, all are sorted together; then number_of_fragments are kept.
//
// The span fragmenter also leaves no last fragment shorter than half of fragment_size and never cuts inside a marked
// phrase; the simple one cuts by length alone.

namespace fintan::server {

class PlainHighlighter final : public Highlighter {
 public:
  std::vector<std::string> fragments(const std::vector<std::string>& values, const HighlightField& field) const override;
};

}  // namespace fintan::server
