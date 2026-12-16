//! Linux clipboard and text injection through desktop helpers.
//!
//! Wayland sessions use `wl-clipboard` and `ydotool`; X11 sessions use
//! `xclip` and `xdotool` (the same helper tools the C++ build depends on).

use std::io::Write;
use std::process::{Command, Stdio};

/// One delivered piece of text.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct TextOutputOptions {
    pub use_clipboard: bool,
    pub copy_to_clipboard: bool,
    pub restore_clipboard: bool,
    pub replace_selection: bool,
}

/// Which display server tools to use.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SessionKind {
    Wayland,
    X11,
}

/// Picks the session kind from the environment values.
pub fn session_kind(wayland: Option<&str>, display: Option<&str>) -> Option<SessionKind> {
    if wayland.is_some_and(|value| !value.is_empty()) {
        Some(SessionKind::Wayland)
    } else if display.is_some_and(|value| !value.is_empty()) {
        Some(SessionKind::X11)
    } else {
        None
    }
}

fn current_session() -> Result<SessionKind, String> {
    resolve_session(
        std::env::var("WAYLAND_DISPLAY").ok().as_deref(),
        std::env::var("DISPLAY").ok().as_deref(),
        helper_available("wl-copy"),
    )
    .ok_or_else(|| "no Wayland or X11 display is available".to_owned())
}

/// Picks the backend from the environment and helper availability: Wayland
/// only when its tools exist, X11 otherwise.
pub fn resolve_session(
    wayland: Option<&str>,
    display: Option<&str>,
    wayland_tools: bool,
) -> Option<SessionKind> {
    let wayland = wayland.is_some_and(|value| !value.is_empty());
    let x11 = display.is_some_and(|value| !value.is_empty());
    if wayland && wayland_tools {
        Some(SessionKind::Wayland)
    } else if x11 {
        Some(SessionKind::X11)
    } else if wayland {
        Some(SessionKind::Wayland)
    } else {
        None
    }
}

fn helper_available(name: &str) -> bool {
    std::env::var_os("PATH").is_some_and(|path| {
        std::env::split_paths(&path).any(|directory| directory.join(name).is_file())
    })
}

/// Clipboard read and write commands for a session.
fn clipboard_commands(
    kind: SessionKind,
) -> (
    &'static str,
    &'static [&'static str],
    &'static str,
    &'static [&'static str],
) {
    match kind {
        SessionKind::Wayland => ("wl-copy", &[], "wl-paste", &["-n"]),
        SessionKind::X11 => (
            "xclip",
            &["-selection", "clipboard"],
            "xclip",
            &["-selection", "clipboard", "-o"],
        ),
    }
}

/// Keyboard commands: paste shortcut and literal typing.
fn paste_command(kind: SessionKind) -> (&'static str, Vec<String>) {
    match kind {
        SessionKind::Wayland => (
            "ydotool",
            vec![
                "key".to_owned(),
                "29:1".to_owned(),
                "47:1".to_owned(),
                "47:0".to_owned(),
                "29:0".to_owned(),
            ],
        ),
        SessionKind::X11 => (
            "xdotool",
            vec![
                "key".to_owned(),
                "--clearmodifiers".to_owned(),
                "ctrl+v".to_owned(),
            ],
        ),
    }
}

fn type_command(kind: SessionKind, text: &str) -> (&'static str, Vec<String>) {
    match kind {
        SessionKind::Wayland => ("ydotool", vec!["type".to_owned(), text.to_owned()]),
        SessionKind::X11 => (
            "xdotool",
            vec![
                "type".to_owned(),
                "--clearmodifiers".to_owned(),
                "--".to_owned(),
                text.to_owned(),
            ],
        ),
    }
}

/// Writes `text` to the desktop clipboard.
pub fn set_clipboard_text(text: &str) -> Result<(), String> {
    let kind = current_session()?;
    let (program, args, _, _) = clipboard_commands(kind);
    let mut child = Command::new(program)
        .args(args)
        .stdin(Stdio::piped())
        .spawn()
        .map_err(|error| format!("cannot start {program}: {error}"))?;
    if let Some(mut stdin) = child.stdin.take() {
        stdin
            .write_all(text.as_bytes())
            .map_err(|error| error.to_string())?;
    }
    let status = child.wait().map_err(|error| error.to_string())?;
    if !status.success() {
        return Err(format!("{program} failed"));
    }
    Ok(())
}

/// Reads the desktop clipboard text.
pub fn clipboard_text() -> Option<String> {
    let kind = current_session().ok()?;
    let (_, _, program, args) = clipboard_commands(kind);
    let output = Command::new(program).args(args).output().ok()?;
    if !output.status.success() {
        return None;
    }
    Some(String::from_utf8_lossy(&output.stdout).into_owned())
}

fn run(program: &str, args: &[String]) -> Result<(), String> {
    let status = Command::new(program)
        .args(args)
        .status()
        .map_err(|error| format!("cannot start {program}: {error}"))?;
    if status.success() {
        Ok(())
    } else {
        Err(format!("{program} failed"))
    }
}

/// Types `text` into the focused window.
pub fn type_text(text: &str) -> Result<(), String> {
    if text.is_empty() {
        return Ok(());
    }
    let kind = current_session()?;
    let (program, args) = type_command(kind, text);
    run(program, &args)
}

/// Sends the paste shortcut to the focused window.
pub fn paste_shortcut() -> Result<(), String> {
    let kind = current_session()?;
    let (program, args) = paste_command(kind);
    run(program, &args)
}

/// Sends the copy shortcut to the focused window.
///
pub fn send_copy_shortcut() -> Result<(), String> {
    let kind = current_session()?;
    let (program, args) = match kind {
        SessionKind::Wayland => (
            "ydotool",
            vec![
                "key".to_owned(),
                "29:1".to_owned(),
                "46:1".to_owned(),
                "46:0".to_owned(),
                "29:0".to_owned(),
            ],
        ),
        SessionKind::X11 => (
            "xdotool",
            vec![
                "key".to_owned(),
                "--clearmodifiers".to_owned(),
                "ctrl+c".to_owned(),
            ],
        ),
    };
    run(program, &args)
}

/// Sends Enter to the focused window.
pub fn send_enter_key() -> Result<(), String> {
    let kind = current_session()?;
    let (program, args) = match kind {
        SessionKind::Wayland => (
            "ydotool",
            vec!["key".to_owned(), "28:1".to_owned(), "28:0".to_owned()],
        ),
        SessionKind::X11 => ("xdotool", vec!["key".to_owned(), "Return".to_owned()]),
    };
    run(program, &args)
}

/// Delivers `text` to the active window, typing or pasting per `options`.
pub fn output_text(text: &str, options: TextOutputOptions) -> Result<(), String> {
    if text.is_empty() {
        return Ok(());
    }
    if !options.use_clipboard {
        let result = type_text(text);
        if result.is_err() || !options.copy_to_clipboard {
            return result;
        }
        return set_clipboard_text(text);
    }
    let restore = options.restore_clipboard && !options.copy_to_clipboard;
    let previous = if restore { clipboard_text() } else { None };
    set_clipboard_text(text)?;
    let pasted = paste_shortcut();
    if restore {
        std::thread::sleep(std::time::Duration::from_millis(100));
        match previous {
            Some(previous) => {
                let _ = set_clipboard_text(&previous);
            }
            None => {}
        }
    }
    pasted
}

#[cfg(test)]
mod tests {
    use super::{SessionKind, clipboard_commands, paste_command, session_kind, type_command};

    #[test]
    fn detects_the_session_kind() {
        assert_eq!(
            session_kind(Some("wayland-0"), Some(":0")),
            Some(SessionKind::Wayland)
        );
        assert_eq!(session_kind(None, Some(":0")), Some(SessionKind::X11));
        assert_eq!(session_kind(Some(""), Some(":0")), Some(SessionKind::X11));
        assert_eq!(session_kind(None, None), None);
    }

    #[test]
    fn selects_helper_commands() {
        let (copy, _, paste, _) = clipboard_commands(SessionKind::Wayland);
        assert_eq!(copy, "wl-copy");
        assert_eq!(paste, "wl-paste");
        let (copy, _, _, _) = clipboard_commands(SessionKind::X11);
        assert_eq!(copy, "xclip");
        let (program, args) = paste_command(SessionKind::Wayland);
        assert_eq!(program, "ydotool");
        assert_eq!(args[0], "key");
        let (program, args) = type_command(SessionKind::X11, "hello");
        assert_eq!(program, "xdotool");
        assert_eq!(args.last().unwrap(), "hello");
    }
}

