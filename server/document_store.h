//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "fintan/index/manifest.h"
#include "fintan/index/source.h"
#include "fintan/schema/document.h"
#include "fintan/store/store.h"

// fintand's documents and their change log (design 9.1): the truth an index is built from, and the library's
// DocumentSource. One owner per index, under its lease in the owners' scope, orders the index's writes: `_seq_no` is
// the log position, `_primary_term` the lease's epoch, and conditions are checked on the owner. A write only adds keys,
// each named by the `_seq_no` and epoch that wrote it, so a stale owner's late writes are told apart by the term
// table and ignored, and remove nothing. Any node reads.

namespace fintan::server {

// The index is owned by another node, or by none this node could take: the write goes to its owner. `holder`: the
// owner's node id, as bytes, when the store named it on refusing this node.
class NotOwner : public std::runtime_error {
 public:
  explicit NotOwner(const std::string& what, std::optional<std::string> holder = std::nullopt) : std::runtime_error(what), _holder(std::move(holder)) {}

  const std::optional<std::string>& holder() const { return _holder; }

 private:
  std::optional<std::string> _holder;
};

// A write's condition did not hold, as Elasticsearch's version_conflict_engine_exception.
class VersionConflict : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// A write's conditions: Elasticsearch's if_seq_no and if_primary_term (given together), and op_type=create.
struct Expect {
  std::optional<std::uint64_t> if_seq_no;
  std::optional<std::uint64_t> if_primary_term;
  bool create = false;
};

enum class Result { created, updated, deleted, not_found };

struct Written {
  Result result = Result::created;
  std::uint64_t seq_no = 0;  // none for not_found
  std::uint64_t primary_term = 0;
  std::uint64_t version = 0;
};

// One document's change in a batch: its new source, or none to delete it.
struct Edit {
  std::string id;
  std::optional<std::string_view> source;
  Expect expect;
};

// What became of an Edit: what it wrote, or why it did not.
struct Attempt {
  std::optional<Written> written;
  std::exception_ptr failed;
};

struct Stored {
  std::string source;
  std::uint64_t seq_no = 0;
  std::uint64_t primary_term = 0;
  std::uint64_t version = 0;
};

class DocumentStore final : public index::DocumentSource {
 public:
  // A source's fields as the index's schema reads them; the store sets the document's id and version.
  using Decode = std::function<schema::Document(std::string_view index, std::string_view source)>;
  // Called after each write lands, with its index: the root tells the library's Indexes.
  using Changed = std::function<void(std::string_view index)>;

  // `sources`: the documents' sources. `documents`: the server's register space. `owners`: the index owners' leases,
  // each named by its index.
  DocumentStore(store::Objects& sources, store::Registers& documents, store::Leases& owners, Decode decode, Changed changed)
      : _sources(sources), _documents(documents), _owners(owners), _decode(std::move(decode)), _changed(std::move(changed)) {}

  // Writes the document's source, on the index's owner: takes the owner's lease if it is free, throws NotOwner if
  // another node holds it, VersionConflict if `expect` does not hold, std::invalid_argument for an index name or id
  // Elasticsearch refuses (an id is 1 to schema::kMaxDocumentId bytes), store::Unavailable if the store refused.
  Written put(std::string_view index, std::string_view id, std::string_view source, const Expect& expect = {});
  // Deletes the document, as put; a document not there answers not_found and writes nothing.
  Written remove(std::string_view index, std::string_view id, const Expect& expect = {});

  // The edits in order, at most kWriteBatch, all that can be made in one commit; each sees those before it, and answers
  // for itself what put or remove would have returned or thrown. A commit the store refused, or whose answer was lost,
  // is every edit's that was in it. Throws, with nothing written, as put does for the index, its owner, and a store that
  // refused before the first edit.
  std::vector<Attempt> write(std::string_view index, const std::vector<Edit>& edits);
  static constexpr std::size_t kWriteBatch = 500;

  // Makes this node the index's owner, as a write does: takes the owner's lease if it is free; throws NotOwner if
  // another node holds it. The server claims an index before it changes its mapping, creates or drops it.
  void claim(std::string_view index);
  // Removes every register under the index's name (its documents, its log, its terms and whatever else the server keeps
  // there), on its owner, in commits of at most kClearBatch removals; the next write starts the log again at 1. Throws
  // as put does. A create after a drop finds none of the earlier index's documents.
  void clear(std::string_view index);
  static constexpr std::size_t kClearBatch = 1000;

  // The document as this node's view holds it, on any node; none if it is not there or deleted.
  std::optional<Stored> get(std::string_view index, std::string_view id);
  // Each (index, id) as get would answer it, in their order: every register read from one view of the space and the
  // sources read together, so a page of hits costs one view and one batch (ceiling 3). Throws as get does, for any.
  std::vector<std::optional<Stored>> get_many(const std::vector<std::pair<std::string, std::string>>& wanted);

  // The cursor is a `_seq_no` in decimal, or empty for a walk of the documents then the log; each change's version is
  // its `_seq_no`. Throws std::invalid_argument for a cursor this store did not give, or a limit of 0.
  index::Changes changes_since(std::string_view index, std::string_view cursor, std::size_t limit) override;

 private:
  struct Owned {
    index::WriterLease lease;
    std::uint64_t next = 0;  // the next _seq_no
  };

  struct Terms {
    std::map<std::uint64_t, std::uint64_t> start;  // epoch to its first _seq_no
    // Whether a key written at `seq` under `epoch` is the epoch's that owns seq.
    bool valid(std::uint64_t seq, std::uint64_t epoch) const;
  };

  struct Current {
    std::uint64_t seq = 0;
    std::uint64_t epoch = 0;
    std::uint64_t version = 0;
    bool deleted = false;
    std::string object;
  };

  Owned& own(std::string_view index);
  using Listed = std::vector<std::pair<std::string, std::string>>;
  Terms terms(std::string_view index);
  static Terms terms_of(std::string_view index, const Listed& listed);
  static std::string doc_prefix(std::string_view index, std::string_view hex);
  std::optional<Current> current(std::string_view index, std::string_view hex, const Terms& terms);
  static std::optional<Current> current_of(std::string_view index, std::string_view hex, const Listed& listed, const Terms& terms);
  // One edit, its source put already or failed to be, its _seq_no taken and its registers added to `ops` unless it writes nothing; `written` holds what the
  // batch's earlier edits made of their documents, by the id in hex.
  Written plan(std::string_view index, const Edit& edit, const store::Put& put, Owned& owned, const Terms& terms, std::map<std::string, Current>& written,
               std::vector<store::RegisterOp>& ops);
  std::optional<schema::Document> document(std::string_view index, std::string_view id, std::uint64_t version, const std::string& object);

  store::Objects& _sources;
  store::Registers& _documents;
  store::Leases& _owners;
  Decode _decode;
  Changed _changed;
  std::map<std::string, Owned, std::less<>> _owned;
};

}  // namespace fintan::server
