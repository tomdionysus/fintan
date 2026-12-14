# Fintan: active plan

## Resume here

Fintan, "The Full-Text Index", is a library and a server with no code yet. The design is
`TODO/2026-12-14-design.md`; the record is `TODO/COMPLETED.md`; the session's directives
are `CLAUDE.md` (local) and `CLAUDE.local.md`; `LLMS.yaml` maps the project for readers
outside it. Next, in order:

1. Step 1, the scaffold, in the stack dialect (`/Users/tom/devroot/CLAUDE-STYLE-2026.md`,
   its checklist): LICENSE, `.clang-format`; CMake with install and export
   (`fintan::fintan`), the version header; two targets from the start, the library and
   the server `fintand` (`tools/fintand.cpp`, `--version` only); `fintan_tests` with the
   version test, the IoC check (`tools/fintand.cpp` the root) and the dependency check of
   design 1 (the library includes only `fintan/`, `dannan/`, `dagda/` and the standard
   library, never the server); `tools/ci.sh` and the hosted CI set from Dannan; README
   (linking `LLMS.yaml`, and `LLMS.yaml` then naming README and CONTRIBUTING),
   CONTRIBUTING. `docs/principles-and-laws.md` is written. `LLMS.yaml` passes the
   LLMS.yaml checker (`build/llms-venv`, from `../LLMS.yaml/checker`); run it again
   after changing the manifest. Anghammarad's scaffold (`../anghammarad`, commits 3645efe to 320420b) is the
   same shape on the same pins and may be copied from; that tree is read only here.
   In progress (2026-12-14): read Anghammarad's CMake, version header, IoC check,
   version test, tools and `tools/ci.sh`; next read Dagda's install and export
   (`dagda/CMakeLists.txt`, `dagda/cmake/dagdaConfig.cmake.in`) and its `package` step,
   since Fintan, unlike Anghammarad, is an installed library; then write the scaffold,
   gate it on the cluster (`tools/ci.sh release` under a claim), commit and push.
2. Then the design's order of work (section 8): library steps 1 to 7, server steps 8
   to 11.

Facts that shape the work (from Anghammarad's plan, 2026-12-14):
- GitHub Actions is refused for billing across the stack; CI of record is
  `tools/ci.sh <step>` on the build cluster. The workflows are still written.
- Push names its branch (`git push origin develop`, `git push forge develop`), never a
  wildcard.

Waits on Tom:
- Pushing: both remotes exist and are empty; nothing is pushed until Tom says push.

Who waits on Fintan:
- Anghammarad, on steps 1 to 5, for its mail search (its plan's step 12). Its host
  contract is design 6; the mail host's space is `ang.fintan`, and it supplies its own
  fenced writer and epoch (design 4).

Owed to siblings (their trees, not edited from here):
- Dannan's `LLMS.yaml` lists the Tir stack's projects; Fintan should join that list
  when Dannan's session next touches it.
- Dagda has no `LLMS.yaml`; Fintan's names Dagda by repository until it does.

## Decisions

- Fintan is also a server (Tom, 2026-12-14): `fintand`, in this repository as its own
  target, serving the Elasticsearch 8 API, core and aggregations (design 9). It keeps its
  own documents and change log in Dagda at full durability, and its indexes stay derived
  from them. Segment format 1 therefore carries keyword columns, offsets and an ordered
  term dictionary, and adding a field needs no rebuild. Its HTTP and TLS are Dannan's.
- `fintand`'s authentication is a plugin, Lugh the important one (Tom, 2026-12-14):
  one authenticator port, a Lugh adapter built when Lugh is found, no user store of
  Fintan's own, loopback only with none configured (design 9).
- Name (Tom, 2026-12-14): Fintan, after Fintan mac Bochra; namespace `fintan::`, target
  `fintan::fintan`, tagline "The Full-Text Index".
- Its own repository (Tom, 2026-12-14), not a directory inside Anghammarad. Remotes:
  `origin` github.com/tomdionysus/fintan (private), `forge`
  git.tomcully.com/tomdionysus/fintan (private, made by Ilmarinen), both empty.
- Pins: build on what Anghammarad builds on, packaged Dannan 0.14.2 and Dagda 0.8.5, until a
  Dagda on Dannan 0.16 exists (the cut after Dagda 0.9.0, unscheduled; the coordinator,
  2026-12-14). Dagda 0.8.6 fixes `heads().caught_up` staying false after a heal; take it
  when packaged.
- Facts from Dagda's session (2026-12-14) that bear on the design: Dagda's register
  compare-and-set is checked only on the writing node's view, so one winner across the
  cluster needs Dannan's `Registers::apply` or the epoch-per-register scheme of design 4;
  the collector frees objects registers stop naming with no provider of ours.
