# AttoXP Desktop

Native desktop adapters for macOS, Windows and Linux.

**Status:** real AppKit, GTK4 and Win32 adapters under `native/`, which run any `.atto` guest. Try `AXP_ACTION=smoke bash scripts/build-unix.sh`, or `scripts/build-windows.ps1` on Windows. `native/desktop_counter.c` is the older headless counter slice.


## An app that is an Atto process

An app can be a whole Atto process with several actors and several screens. Each screen is
a window here (macOS and Linux). `apps/todo` in atto-xp-examples is one:

```sh
bash scripts/build-atto-app.sh vendor/attoxp/atto-xp-examples/guest/todo.ll /path/to/atto-source.llvm .build/todo-process
AXP_ATTO_APP=$PWD/.build/todo-process/libatto-app.a \
AXP_ATTO_INCLUDE=/path/to/atto-source.llvm/src/main/cpp/oreslang/runtime \
AXP_APP_NAME=todo AXP_ACTION=run bash scripts/build-unix.sh
```

With `AXP_ACTION=smoke` a script types and clicks in the real widgets. `AXP_SCREENSHOT`
then names a folder for a picture of each step (macOS). `tests/todo_process.sh` starts the
app several times and checks that it keeps its list.

Each app has one folder for its data: `~/Library/Application Support/<bundle id>` on macOS
and `~/.local/share/org.attoxp.<app>` on Linux. `AXP_DATA` names another one. One copy of
the app has the folder at a time. Another copy, or an app whose folder can't be made, still
starts, and is refused each file, so that it can say that it doesn't save. On Linux, opening
the app again shows the window that is open.

## Scope

## Strict compiler-generated IR input

`axp --guest-origin compiler` supplies an exact SHA-256 pin for its generated
LLVM guest object. When running a platform script directly, require it explicitly:

```sh
AXP_REQUIRE_PINNED_GUEST=1 \
AXP_GUEST_LL=/absolute/path/to/counter.ll \
AXP_GUEST_LL_SHA256=<64-lowercase-hex-SHA256> \
AXP_APP_NAME=counter AXP_ACTION=smoke bash scripts/build-unix.sh
```

Windows uses the same environment variables with
`pwsh -File scripts/build-windows.ps1`. The scripts validate the IR bytes
before compilation and after linking and reject symlinks, stale inputs, and
noncanonical digests. Test without native UI dependencies using
`bash tests/pinned_guest_ir.test.sh` and on PowerShell using
`pwsh -File tests/pinned_guest_windows.test.ps1`.
Byte checks do not establish signed provenance or GUI/device readiness.


Window lifecycle, UI-thread dispatcher, native handles, capability boundaries and platform-specific accessibility semantics.

## First AttoLang source

`src/desktop_admission.atto` — Reference-only UI-thread/scene/ownership admission predicates.

## First acceptance milestone

Implement and validate real desktop host adapters, per-OS packaging, accessibility and compiled guest execution. Not part of initial M0 mobile parity.

## Project conventions

- Language: **AttoLang**, source extension `.atto`. Legacy `.ores` and older repository naming remain compatibility concerns outside this seed.
- Status per target, and what is not done: [STATUS.md](https://github.com/atto-xp/atto-xp-docs/blob/main/docs/STATUS.md). `.atto` files under `src/` are still pure policy references unless stated otherwise.
- Every native mutation must execute on the platform UI thread, after fresh lifecycle/ownership and relevant permission checks. Messages carry serializable values only, never native views or functions.
- Evidence classes are separate: source/host reference, ABI link, compiler-produced guest, simulator/emulator, and physical device. Zero-step CI is `NOT_EXECUTED`.

## Tracking and dependencies

See [M0 security and evidence gates](https://github.com/ores-truffle-oreslang/oreslang-platform-conformance/issues/329) and its [draft conformance contract](https://github.com/ores-truffle-oreslang/oreslang-platform-conformance/pull/330). Native and compiler work depends on existing AttoLang LLVM, Java/GraalVM, Wasm, .NET and Forge repositories; this repository does not fork a compiler. Cross-organization copying of private code is not authorized merely by linking these resources.
