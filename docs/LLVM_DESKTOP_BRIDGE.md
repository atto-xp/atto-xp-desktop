# Runnable LLVM-to-desktop counter host boundary

Run `make llvm-bridge`. Clang compiles authored LLVM IR, links it with
the real C desktop counter and preflight implementation, and runs a binary
that must return **42**. The native gate checks owner, scene/window,
generation, UI thread, explicit trusted capability, revision and closure.

This is a real LLVM IR -> C ABI -> native host execution check. The IR is
**not** emitted by the AttoLang compiler and no real desktop GUI is shown.
The standalone `src/desktop_llvm_counter.atto` remains a canonical LLVM
frontend fixture candidate pending compiler-backed execution evidence.
