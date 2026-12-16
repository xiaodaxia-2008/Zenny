//! Linux selection revision through the PRIMARY selection or a copy shortcut.

use std::process::Command;

use crate::text_input::{
    TextOutputOptions, clipboard_text, output_text, send_copy_shortcut, set_clipboard_text,
};

/// Reads the focused selection, passes it to `revise` and injects the result.
pub fn revise_active_selection(
    revise: impl FnOnce(&str) -> Result<String, String>,
    options: TextOutputOptions,
) -> Result<(), String> {
    let selection = read_selection()?;
    if selection.trim().is_empty() {
        return Err("no selected text".to_owned());
    }
    let revised = revise(&selection)?;
    let text = revised.trim();
    if text.is_empty() || text == selection.trim() {
        return Ok(());
    }
    output_text(text, options).map_err(|error| format!("revision input: {error}"))
}

/// Uses the PRIMARY selection when it holds text, otherwise copies the
/// selection with the copy shortcut and restores the clipboard.
fn read_selection() -> Result<String, String> {
    if let Some(text) = primary_selection()
        && !text.trim().is_empty()
    {
        return Ok(text);
    }
    let previous = clipboard_text();
    send_copy_shortcut()?;
    std::thread::sleep(std::time::Duration::from_millis(150));
    let copied = clipboard_text().unwrap_or_default();
    if let Some(previous) = previous {
        let _ = set_clipboard_text(&previous);
    }
    if copied.trim().is_empty() {
        return Err("selection is not text".to_owned());
    }
    Ok(copied)
}

fn command_exists(name: &str) -> bool {
    std::env::var_os("PATH").is_some_and(|path| {
        std::env::split_paths(&path).any(|directory| directory.join(name).is_file())
    })
}

fn primary_selection() -> Option<String> {
    let output = if std::env::var_os("WAYLAND_DISPLAY").is_some() && command_exists("wl-paste") {
        Command::new("wl-paste").args(["-p", "-n"]).output().ok()?
    } else if std::env::var_os("DISPLAY").is_some() {
        Command::new("xclip")
            .args(["-selection", "primary", "-o"])
            .output()
            .ok()?
    } else {
        return None;
    };
    if !output.status.success() {
        return None;
    }
    Some(String::from_utf8_lossy(&output.stdout).into_owned())
}

#[cfg(test)]
mod tests {
    #[test]
    fn reports_an_error_without_a_display() {
        if std::env::var_os("DISPLAY").is_some() || std::env::var_os("WAYLAND_DISPLAY").is_some() {
            eprintln!("skipping: a display is available, the helper tools decide");
            return;
        }
        let error =
            super::revise_active_selection(|_| Ok(String::new()), Default::default()).unwrap_err();
        assert_eq!(error, "no selected text");
    }
}

