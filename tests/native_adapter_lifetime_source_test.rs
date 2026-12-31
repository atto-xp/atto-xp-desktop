//! Static adapter source hardening checks; GUI execution is a separate workflow.
//! Rust port of the former Python source test (Python test tooling is frozen).
use std::fs;
use std::path::PathBuf;

fn root() -> PathBuf {
    // Compiled with plain `rustc --test` from the repository root.
    PathBuf::from(".")
}

fn check(win: &str, mac: &str, linux: &str) -> Result<(), String> {
    let required: &[(&str, &str, &str)] = &[
        ("win-epoch", "win", "axp_drain_accepts(&g_epoch, ticket, (uintptr_t)g_app)"),
        ("win-child-hwnd", "win", "(HWND)lparam == g_nodes[id].hwnd"),
        ("win-child-parent", "win", "GetParent(g_nodes[id].hwnd) == g_window"),
        ("win-real-negative", "win", "ATTOXP_WIN32_FORGED_BUTTON_COMMAND_REJECTED"),
        ("win-wrong-control", "win", "{MAKEWPARAM(id, BN_CLICKED), (LPARAM)g_window}"),
        ("win-wrong-id", "win", "{MAKEWPARAM(0, BN_CLICKED), (LPARAM)g_nodes[id].hwnd}"),
        ("win-wrong-code", "win", "{MAKEWPARAM(id, BN_DOUBLECLICKED), (LPARAM)g_nodes[id].hwnd}"),
        ("win-stale-message", "win", "ATTOXP_WIN32_STALE_DRAIN_POINTER_REJECTED"),
        ("win-teardown", "win", "axp_drain_retire(&g_epoch, (uintptr_t)retiring);"),
        (
            "win-unknown-kind",
            "win",
            "if (kind != AXP_NODE_COLUMN && kind != AXP_NODE_ROW && kind != AXP_NODE_TEXT && kind != AXP_NODE_BUTTON)\n    return AXP_UI_UNSUPPORTED;",
        ),
        ("mac-scheduled-pointer", "mac", "axp_drain_accepts(&g_epoch, ticket, (uintptr_t)g_app)"),
        ("mac-teardown", "mac", "axp_drain_retire(&g_epoch, (uintptr_t)retiring);"),
        ("linux-scheduled-pointer", "linux", "axp_drain_accepts(&g_epoch, *ticket, (uintptr_t)g_app)"),
        ("linux-teardown", "linux", "axp_drain_retire(&g_epoch, (uintptr_t)retiring);"),
    ];
    for (name, which, pattern) in required {
        let source = match *which {
            "win" => win,
            "mac" => mac,
            _ => linux,
        };
        if !source.contains(pattern) {
            return Err(format!("missing adapter lifetime fence: {name}"));
        }
    }
    if win.contains("axp_app_drain((axp_app *)lparam);") || win.contains("(axp_app *)lparam == g_app") {
        return Err("stale Win32 message pointer consumed".into());
    }
    if mac.contains("dispatch_async(dispatch_get_main_queue(), ^{ axp_app_drain(app); });")
        || mac.contains("g_app == app")
    {
        return Err("stale AppKit dispatch pointer consumed".into());
    }
    if linux.contains("g_app == (axp_app *)app") {
        return Err("GTK stale-pointer equality alone is ABA-unsafe".into());
    }
    Ok(())
}

fn sources() -> (String, String, String) {
    let r = root();
    (
        fs::read_to_string(r.join("native/windows/attoxp_win32.c")).unwrap(),
        fs::read_to_string(r.join("native/macos/attoxp_appkit.m")).unwrap(),
        fs::read_to_string(r.join("native/linux/attoxp_gtk.c")).unwrap(),
    )
}

fn mutate_once(haystack: &str, needle: &str, replacement: &str) -> String {
    assert_eq!(haystack.matches(needle).count(), 1, "mutation needle not unique: {needle}");
    haystack.replacen(needle, replacement, 1)
}

#[test]
fn real_source_guards() {
    let (win, mac, linux) = sources();
    check(&win, &mac, &linux).unwrap();
}

#[test]
fn real_win32_forged_command_guard_mutation() {
    let (win, mac, linux) = sources();
    let mutated = mutate_once(&win, "(HWND)lparam == g_nodes[id].hwnd", "1");
    assert!(check(&mutated, &mac, &linux).unwrap_err().contains("win-child-hwnd"));
    println!("ATTOXP_WIN32_COMMAND_SOURCE_MUTANT_CAUGHT");
}

#[test]
fn real_win32_parent_authority_guard_mutation() {
    let (win, mac, linux) = sources();
    let mutated = mutate_once(&win, "GetParent(g_nodes[id].hwnd) == g_window", "1");
    assert!(check(&mutated, &mac, &linux).unwrap_err().contains("win-child-parent"));
    println!("ATTOXP_WIN32_PARENT_SOURCE_MUTANT_CAUGHT");
}

#[test]
fn real_win32_unknown_kind_guard_mutation() {
    let (win, mac, linux) = sources();
    let mutated = mutate_once(&win, "kind != AXP_NODE_BUTTON)\n    return AXP_UI_UNSUPPORTED;", "kind != AXP_NODE_BUTTON)\n    return AXP_UI_OK;");
    assert!(check(&mutated, &mac, &linux).unwrap_err().contains("win-unknown-kind"));
    println!("ATTOXP_WIN32_UNKNOWN_KIND_SOURCE_MUTANT_CAUGHT");
}

#[test]
fn real_macos_async_app_pointer_mutation() {
    let (win, mac, linux) = sources();
    let mutated = mutate_once(&mac, "axp_drain_accepts(&g_epoch, ticket, (uintptr_t)g_app)", "1");
    assert!(check(&win, &mutated, &linux).unwrap_err().contains("mac-scheduled-pointer"));
    println!("ATTOXP_APPKIT_ASYNC_POINTER_SOURCE_MUTANT_CAUGHT");
}

#[test]
fn real_gtk_async_app_pointer_mutation() {
    let (win, mac, linux) = sources();
    let mutated = mutate_once(&linux, "axp_drain_accepts(&g_epoch, *ticket, (uintptr_t)g_app)", "1");
    assert!(check(&win, &mac, &mutated).unwrap_err().contains("linux-scheduled-pointer"));
    println!("ATTOXP_GTK_IDLE_POINTER_SOURCE_MUTANT_CAUGHT");
}
