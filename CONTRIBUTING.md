# Contributing to Fintan

Everyone taking part follows the [Code of Conduct](CODE_OF_CONDUCT.md).

## Read first

`TODO/ACTIVE.md` is the plan and `TODO/COMPLETED.md` is the record. `TODO/2026-12-14-design.md`
is the design the plan builds, and `LLMS.yaml` the project map. Fintan is a hosted system of the
Tir stack, which has one set of conventions: Dannan the network layer (`../dannan`), Dagda the
store (`../dagda`), Lugh the directory (`../lugh`), and Anghammarad (`../anghammarad`), the
first host of the library. Fintan uses Dannan for everything it does on the network, its HTTP
server and TLS included, and Dagda for everything it keeps, and writes neither again. Other
projects are used through their `LLMS.yaml` first, then the documents it names.

`docs/principles-and-laws.md` states the stack's scheduling laws and self-healing disciplines in
a search index's terms, numbered as everywhere in the stack; a change to scheduling, admission,
retry or recovery cites them.

## Two targets

- `fintan::fintan`, the library, installed and exported. It links Dannan and Dagda only. Its
  sources include `fintan/`, `dannan/`, `dagda/` and the standard library, never the server's
  code or an authenticator's; the dependency check
  (`fintan/test/dependency_check_test.cpp`) fails on anything else.
- `fintand`, the server, a host of the library like any other. `-DFINTAN_BUILD_SERVER=OFF`
  builds the library alone.
- `plugins/auth_lugh/`, the Lugh authentication plugin: a shared library loaded by `fintand`
  at run time behind a C ABI, built only with `-DFINTAN_BUILD_AUTH_LUGH=ON`, as it alone
  needs `lugh-dev`. Its root is its `plugin.cpp`. `fintand` never links Lugh; only the loader calls `dlopen`, and the dependency check
  keeps Lugh's headers inside the plugin.

## Branches

- `main` is the last stable state. Nothing is committed to it directly; stable states reach it
  by merging `develop`.
- `develop` is where work happens.
- Work that needs isolation branches off `develop` as `feature/<short-name>` and merges back
  into `develop`.

## Tags and releases

- Tags are exactly `x.y.z` semver: annotated, no `v` prefix, no suffix, cut from `main`.
- The tag, the CMake `project(... VERSION ...)`, `fintan::library_version()` and
  `fintand --version` are the same number (`version_test.cpp` checks the header and the
  library).
- The library's SONAME and package version are the whole version: a host built against one
  release refuses another until a release promises an ABI.
- `CHANGELOG.md` gets the release's entry before it is tagged. Moving a dependency's pin gets a
  line too, saying what its release notes changed here, or why nothing did.

## Commits

- Subjects are short imperative prose. No emoji, no ticket prefixes.
- Keep unrelated changes in separate commits: a move, a rename, a fix and a feature are four
  commits. A commit that moves files does not change their content.
- A commit message ends with its last line of prose. No tool attribution trailers.
- `tools/ci.sh check` passes before every commit.
- `LLMS.yaml` moves with the code: a commit that changes what the project offers, depends on,
  publishes or has built (an interface, a dependency or its version, a standard, a document it
  names, its status) updates the map in the same commit, and the map passes the LLMS.yaml
  checker (`checker/check.py` in the LLMS.yaml repository, run from `build/llms-venv`).

## Building and testing

```
cmake -S . -B build -G Ninja -DFINTAN_BUILD_TESTING=ON
cmake --build build
./build/fintan_tests
```

Dannan and Dagda are linked, never copied in: `find_package` finds the installed
`libdannan-dev` and `libdagda-dev` (the tomcully.com apt source), or an install prefix named by
`CMAKE_PREFIX_PATH`, at the minors `FINTAN_DANNAN_MINIMUM` and `FINTAN_DAGDA_MINIMUM` in
`CMakeLists.txt` name. The two move together, with `DANNAN_TAG` and `DAGDA_TAG` in
`tools/ci.sh`: a Dagda is built on one Dannan minor. Boost is the one Dannan's package names.
Building Fintan never touches a sibling checkout.

Run `fintan_tests` directly, never through `ctest`: every test is in it, the units, the IoC and
dependency checks and the index tests on Dagda's fixtures. `tools/ci.sh` holds the CI steps
(`check`, `stack`, `release`, `asan`, `tsan`, `coverage`); it builds Dannan and Dagda from their
tags with the step's compiler and sanitizer, so a sanitizer build instruments the whole stack.
`release` also installs the library and builds and runs a host of the installed package
(`test/package/`). The gates of record run on the build cluster under a claim, at nice 19;
GitHub CI is the public build's check, when it runs.

Every merge to develop is gated by `release`: GCC, warnings as errors, everything built, tests
included, and the whole suite, as Debian's packages are built. A gate of Clang alone is not
enough: from 2026-12-14 to 2027-01-01 no gate used GCC, and 19 faults gathered unseen.
Sanitizers and the full matrix run once per release, not after each fix. Tests run once; a test
that fails at random is a bug to find, never noise. Tests write only inside the build tree
(Dannan's `TempDir`). Time is stepped, never slept. Write tests from the standards and the
design, not from the current behaviour: the test first, seen to fail, then the code. Every
parser of untrusted bytes gets a fuzz target in `fintan/fuzz/`, registered with Dannan's
harness (`dannan/fuzz/fuzz.h`) with seeds that pass its parser: the smoke test runs every
target on each gate, and `-DFINTAN_BUILD_FUZZING=ON` builds each file as a libFuzzer binary
under clang (a replay driver elsewhere). A format with a checksum gets a second target that
seals its input, so the fuzzer's edits reach past the check. The Elasticsearch compatibility suite is C++ in
`fintan_tests`, through Dannan's HTTP client; there is no Python in the tree.

## Dependencies

Dannan and Dagda (Lugh only inside its plugin, `plugins/auth_lugh/`); Boost and OpenSSL 3 as Dannan links them (one
process, one OpenSSL); GoogleTest for the tests. The Unicode tables are generated at build time
from data files kept in the tree. Prefer writing something by hand over adding a library, and
say so if a dependency really is the right call. No RSA in anything Fintan runs or serves: its
TLS certificates are ECDSA or Ed25519.

## Layout

The stack's one layout. For Fintan:

```
CMakeLists.txt                 the project; options FINTAN_BUILD_TESTING, FINTAN_BUILD_SERVER,
                               FINTAN_BUILD_FUZZING, FINTAN_BUILD_AUTH_LUGH,
                               FINTAN_WARNINGS_AS_ERRORS
cmake/fintanConfig.cmake.in    the installed package's config
fintan/CMakeLists.txt          the library target fintan::fintan, installed and exported
fintan/include/fintan/         version.h.in
fintan/unicode/data/           the UCD files the Unicode tables are generated from, with
                               Unicode's licence; replaced whole on a new Unicode version
fintan/analysis/data/          Snowball's English vocabulary and stems, with its BSD licence,
                               the stemmer's test data
fintan/<subsystem>/            header and source side by side, included as
                               "fintan/<subsystem>/x.h"
fintan/test/                   <subsystem>_<thing>_test.cpp, flat, one binary fintan_tests;
                               fixtures in fintan/test/fixtures/ (header-only)
fintan/fuzz/                   libFuzzer targets, <format>_fuzz.cpp, one per parser
server/                        fintand's own components, the static library fintan_server,
                               linked by fintand and the tests; included as "server/x.h"
tools/                         fintand.cpp, the server's composition root; ucd_gen.cpp, the
                               build tool that writes the Unicode tables; ci.sh
plugins/auth_lugh/             the Lugh authentication plugin, loaded at run time
test/package/                  a host of the installed package, built by tools/ci.sh release
docs/                          how it works
TODO/ACTIVE.md, COMPLETED.md   the plan and the record
```

A file pair holds one component: a class and what serves only it. Names are `snake_case` files,
`PascalCase` types, `_member`s, namespaces `fintan::<subsystem>`.

## Errors

An operation that could not happen throws (`std::invalid_argument` for a caller's mistake,
`std::runtime_error` or a named subclass for bytes or a system that refused). An operation that
happened returns its result, and one that happened across shards returns its evidence: the
cursor it reflects and the shards that did not answer, never a bare boolean. A search that finds
nothing succeeds with no hits. What an HTTP client is told is Elasticsearch's own error body and
status.

## Inversion of control

- A component takes its collaborators in its constructor, as references to abstract interfaces
  or as functions, and creates none of them. No singletons, no service locator, no factories, no
  static mutable state.
- Everything outside the process is a port with a real adapter and a fake: clock and timers, the
  store, the host's document source, listeners and streams, the authenticator, files.
- The domain is not abstracted: analysers, segment codecs and scoring are values and functions,
  with a clock injected where they need one.
- The composition root, `tools/fintand.cpp`, names the concrete implementations, wires them by
  hand and stops them in reverse order. A host of the library is its own root. The IoC check
  (`fintan/test/ioc_check_test.cpp`, in `fintan_tests`) fails if anything else names a clock,
  the environment, a thread, a process, a file write, a concrete sink or adapter, or a lock that
  is not Dannan's. An adapter is added to its exemption list in the commit that writes it.

## Style

- Formatting is `.clang-format` (Google base, 160 columns): run `clang-format -i` on the files you
  changed; `tools/ci.sh check` fails on any difference. Two-space indent, `#pragma once`, braces
  on the same line, headers `.h`, constants `inline constexpr` and `snake_case`.
- Every source file, and every CMake file and script, starts with the header block
  (`tools/ci.sh check` looks for it):

  ```
  //
  // Fintan - The Full-Text Index
  //
  // Copyright (C) 2026 Tom Cully <mail@tomcully.com>
  // Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
  //
  ```

- No emoji anywhere.
- Thread-safety annotations on every guarded member; every lock is Dannan's.
- Comments are sparse and explain intent, not mechanics.
