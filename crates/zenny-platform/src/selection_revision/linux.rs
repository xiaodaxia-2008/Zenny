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

    #[test]
    #[ignore = "needs an X11 display with xclip, xdotool and xev"]
    fn revises_the_primary_selection_into_the_focused_window() {
        if std::env::var_os("DISPLAY").is_none() {
            eprintln!("skipping: no X11 display");
            return;
        }
        let log_path = std::env::temp_dir().join("zenny-revision-xev.log");
        let log = std::fs::File::create(&log_path).unwrap();
        let mut xev = std::process::Command::new("xev")
            .stdout(log)
            .stderr(std::process::Stdio::null())
            .spawn()
            .expect("xev starts");
        let mut window = String::new();
        for _ in 0..25 {
            std::thread::sleep(std::time::Duration::from_millis(200));
            let text = std::fs::read_to_string(&log_path).unwrap_or_default();
            window = text
                .lines()
                .find_map(|line| line.strip_prefix("Outer window is "))
                .map(str::trim)
                .unwrap_or_default()
                .to_owned();
            if !window.is_empty() {
                break;
            }
        }
        assert!(!window.is_empty(), "xev window not found");
        assert!(
            std::process::Command::new("xdotool")
                .args(["windowfocus", &window])
                .status()
                .unwrap()
                .success()
        );
        let mut owner = std::process::Command::new("xclip")
            .args(["-selection", "primary"])
            .stdin(std::process::Stdio::piped())
            .spawn()
            .expect("xclip starts");
        {
            use std::io::Write;
            owner
                .stdin
                .take()
                .unwrap()
                .write_all(b"hello world")
                .unwrap();
        }
        std::thread::sleep(std::time::Duration::from_millis(400));
        let result = super::revise_active_selection(
            |text| Ok(text.to_uppercase()),
            crate::text_input::TextOutputOptions::default(),
        );
        let _ = owner.kill();
        let _ = xev.kill();
        let _ = xev.wait();
        let presses = std::fs::read_to_string(&log_path)
            .unwrap_or_default()
            .matches("KeyPress")
            .count();
        result.expect("selection revision succeeds");
        assert!(presses >= "HELLO WORLD".len(), "key presses: {presses}");
    }
}

