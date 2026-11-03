# M1 desktop host preflight

Adds a C11 host-reference implementation with bounded payload/operation
counts, owner and generation fencing, revision checks and explicit UI-thread
and actor-grant parameters. No Window, HWND, NSView, GTK, AppKit or platform
UI lifecycle is implemented; `render` returns `UNSUPPORTED_RENDERER`.

The passed `on_platform_ui_thread` and `actor_capability_valid` are
trusted-host inputs in a reference model, **not authority when supplied by a
guest**. Production implementations must derive the facts from native OS
and runtime context; maintain safe callback lifetime, bounded queues,
cancellation and independent platform tests.

`make test` exercises only the portable host reference, not macOS/Windows/
Linux native view mutation, `.atto` guest compilation or any GUI test.
