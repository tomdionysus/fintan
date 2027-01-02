# Fintan - The Full-Text Index

[![CI](https://github.com/tomdionysus/fintan/actions/workflows/ci.yml/badge.svg)](https://github.com/tomdionysus/fintan/actions/workflows/ci.yml)
[![codecov](https://codecov.io/gh/tomdionysus/fintan/graph/badge.svg)](https://codecov.io/gh/tomdionysus/fintan)
[![CodeQL](https://github.com/tomdionysus/fintan/actions/workflows/codeql.yml/badge.svg)](https://github.com/tomdionysus/fintan/actions/workflows/codeql.yml)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

Fintan is a full-text index in two parts:

- **The library, `fintan::fintan`.** A system that runs on
  [Dannan](https://github.com/tomdionysus/dannan), the network, and
  [Dagda](https://github.com/tomdionysus/dagda), the store, links it to index and search its
  own documents on its own cluster. It links those two and nothing else. Segments are immutable
  Dagda objects, a writer per shard holds a Dagda lease, and readers follow new manifests as
  they are committed.
- **The server, `fintand`.** A host of the library like any other, on a cluster of its own,
  serving the Elasticsearch 8 API: documents, `_bulk`, `_search` with the common Query DSL, and
  aggregations. Sign-in is a plugin, [Lugh](https://github.com/tomdionysus/lugh) the main one;
  with none configured it listens on loopback only, and off loopback it serves TLS only. A
  single-user node takes a token kept in its state directory instead, from loopback only.

Developed with substantial use of AI-assisted implementation. GPL-3.0; see [`LICENSE`](LICENSE).

**Status:** version 0.1.0, the first release ([`CHANGELOG.md`](CHANGELOG.md)). The library
indexes and searches; `fintand` serves the document, bulk and search APIs, a search over one
index or several, a large index's shards searched over the cluster's nodes, cluster health and
the common `_cat` endpoints, and the rest is planned.

**Known differences from Elasticsearch**, to be removed:
- A `long` is held as a double, so a whole number past 2^53 is rounded. In doc values, sort
  values and term queries, 9007199254740993 reads as 9007199254740992, and it compares equal
  to its neighbour; `_source` keeps it exact. Format 3 makes longs exact.
- `fields` and `stored_fields` in a search body are refused as "not yet"; `docvalue_fields`
  is served.

The design is
[`TODO/2026-12-14-design.md`](TODO/2026-12-14-design.md) and the plan is
[`TODO/ACTIVE.md`](TODO/ACTIVE.md).

## Project map

[`LLMS.yaml`](LLMS.yaml) is the machine-readable map of this project: what it is, its
interfaces, the standards it follows, its dependencies and its documents.

## Building

On Debian 13 (arm64), `apt install libfintan-dev` from the tomcully.com apt source installs the
library with `libdannan-dev=0.14.2` and `libdagda-dev=0.8.6`: it names those versions exactly,
as Fintan is built and tested against those pins alone. To build from source, with the same two
packages:

```bash
cmake -S . -B build -G Ninja -DFINTAN_BUILD_TESTING=ON
cmake --build build
./build/fintan_tests
./build/fintand --version
```

A host uses the installed library with `find_package(fintan 0.1.0 CONFIG REQUIRED)` and links
`fintan::fintan`, which brings Dagda and Dannan with it. `-DFINTAN_BUILD_SERVER=OFF` builds the
library alone. [`docs/host-guide.md`](docs/host-guide.md) is the host's guide: wiring the
ports, the document source, ticking, acknowledging, searching and status.
[`docs/formats.md`](docs/formats.md) maps what Fintan keeps in the store.

**0.1.0's indexes are not read by the next minor release.** It replaces the stored formats
with one new format, refuses an index of 0.1.0 with an error naming its format, and leaves
the old files untouched. Keep every index rebuildable from its source.

### The Lugh plugin

With `lugh-dev` 0.8.0 as well, `-DFINTAN_BUILD_AUTH_LUGH=ON` builds `fintand_auth_lugh.so`,
installed in `lib/fintand/` (by the `fintand-auth-lugh` package, in `/usr/lib/<triplet>/fintand/`).
It takes bearer tokens, checked against the keys each Lugh publishes, and with `ldap` set, a
user and password, checked by a bind over LDAPS.

```yaml
auth:
  plugin:
    path: /usr/lib/aarch64-linux-gnu/fintand/fintand_auth_lugh.so
    settings:
      issuers: [https://lugh.example]  # each Lugh whose tokens are taken
      audience: fintan                 # what a token must be for
      ca: /etc/fintan/lugh-ca.pem      # the roots they chain to; left out, the system's
      ldap:                            # left out, a user and password are refused
        host: lugh.example             # port is 636 unless set; TLS 1.3 only
        base_dn: dc=lugh,dc=example    # Lugh's own ldap.base_dn
      client:                          # left out, a token brings no groups
        id: fintan-groups              # the plugin's own client_id, the same at each issuer
        key: /etc/fintan/lugh-key.pem  # its private key, P-256 or Ed25519, with no password
        kid: fintan-1                  # that key's kid, as registered
```

A plain user name is a person's, and `service/NAME` is a service's. Grant these callers access
by group: a user and password bring groups and no scopes, and a token brings scopes and, with
`client` set, its person's groups. A sign-in that succeeds is kept for 30 seconds, and so are a
token's groups, so a changed password, a disabled user or a person taken out of a group may work
that much longer.

Register that client at each Lugh as a `service` that authenticates by `private_key_jwt`, with
the grant type `client_credentials`, the audience `lugh` and the client scope
`lugh:directory.read`. If the groups cannot be read within two seconds, the token is taken
without them and the log says why. An application's own token never has groups.

### A local node's token

A node used by one program on the same machine sets `auth.local_token: true`
(`--auth-local-token`). At its first start it makes `<cluster.state>/local-token`, 43
base64url characters from the system's CSPRNG, mode 0600 and owned by the node's user; the
program reads it and sends `Authorization: Bearer <token>`. That caller is `local`, with every
privilege, the roles included. The token is taken from a loopback peer only, and refused from
any other. The node does not start while the file is wider than 0600, is another user's, or
holds anything but one token; remove it, and the next start makes another. With a plugin as
well, any other credential goes to the plugin.

### Copies

Each object and register space is kept on `storage.copies` nodes (`--storage-copies`), 1 to
16 and 3 by default, and its claims are sought on a majority of them: 2 of 3, 3 of 5. Every
node of a cluster must be given the same count. Keep each node's state path and storage path
together: the node's id keys its data. `_cluster/health` is yellow while fewer nodes hold
data than the copies kept, so a cluster of one sets `storage.copies: 1`.

[`CONTRIBUTING.md`](CONTRIBUTING.md) has the rules, and
[`docs/principles-and-laws.md`](docs/principles-and-laws.md) the priority contract every part
keeps.
