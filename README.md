# AttoXP Desktop

Later native desktop adapters for macOS, Windows and Linux.

**Status:** M0 seed; not a working platform or verified compiler-backed guest.

## Scope

Window lifecycle, UI-thread dispatcher, native handles, capability boundaries and platform-specific accessibility semantics.

## First AttoLang source

`src/desktop_admission.atto` — Reference-only UI-thread/scene/ownership admission predicates.

## First acceptance milestone

Implement and validate real desktop host adapters, per-OS packaging, accessibility and compiled guest execution. Not part of initial M0 mobile parity.

## Project conventions

- Language: **AttoLang**, source extension `.atto`. Legacy `.ores` and older repository naming remain compatibility concerns outside this seed.
- Current status: **M0 SOURCE-ONLY / NOT IMPLEMENTED**. Source predicates are reference oracles, not native enforcement, a compiler pass or working UI framework.
- Every native mutation must execute on the platform UI thread, after fresh lifecycle/ownership and relevant permission checks. Messages carry serializable values only, never native views or functions.
- Evidence classes are separate: source/host reference, ABI link, compiler-produced guest, simulator/emulator, and physical device. Zero-step CI is `NOT_EXECUTED`.

## Tracking and dependencies

See [M0 security and evidence gates](https://github.com/ores-truffle-oreslang/oreslang-platform-conformance/issues/329) and its [draft conformance contract](https://github.com/ores-truffle-oreslang/oreslang-platform-conformance/pull/330). Native and compiler work depends on existing AttoLang LLVM, Java/GraalVM, Wasm, .NET and Forge repositories; this repository does not fork a compiler. Cross-organization copying of private code is not authorized merely by linking these resources.
