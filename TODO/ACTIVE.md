# Fintan: active plan

## Resume here

Fintan, "The Full-Text Index", is a new repository with no code yet. It was designed in
Anghammarad's planning session (2026-12-14) and moved here at Tom's word the same day, to be
built by its own session. Next, in order:

1. Read `/Users/tom/devroot/CLAUDE-STYLE-2026.md` in full, then this repository's design,
   `TODO/2026-12-14-design.md`.
2. Step 1, the scaffold, in the stack dialect: CMake with install and export
   (`fintan::fintan`), the version header, `fintan_tests` with the IoC check and the
   dependency check of design 1, `tools/ci.sh`, README, CONTRIBUTING, LLMS.yaml,
   `docs/principles-and-laws.md` in an index's terms. Anghammarad's scaffold
   (`../anghammarad`, commits 3645efe to 320420b) is the same shape on the same pins and
   may be copied from; it is read only to this session.
3. Then the design's order of work (section 8).

Who waits on what:
- Anghammarad waits on Fintan's steps 1 to 5 for its mail search (its plan's step 12).
  Its host contract is design section 6; the mail host's space is `ang.fintan`, and the
  mail host supplies its own fenced writer and epoch (design 4).
- No remotes yet: creating them is Tom's.

## Decisions

- Name (Tom, 2026-12-14): Fintan, after Fintan mac Bochra; namespace `fintan::`, target
  `fintan::fintan`, tagline "The Full-Text Index".
- Its own repository (Tom, 2026-12-14), not a directory inside Anghammarad.
- Pins: build on what Anghammarad builds on, packaged Dannan 0.14.2 and Dagda 0.8.5, until a
  Dagda on Dannan 0.16 exists (the cut after Dagda 0.9.0, unscheduled; the coordinator,
  2026-12-14). Dagda 0.8.6 fixes `heads().caught_up` staying false after a heal; take it
  when packaged.
- Facts from Dagda's session (2026-12-14) that bear on the design: Dagda's register
  compare-and-set is checked only on the writing node's view, so one winner across the
  cluster needs Dannan's `Registers::apply` or the epoch-per-register scheme of design 4;
  the collector frees objects registers stop naming with no provider of ours.
