//! Placeholder for platforms whose screen capture is not ported yet.

pub fn capture_context_window() -> Result<Vec<u8>, String> {
    Err("desktop capture is not supported on macOS".to_owned())
}

pub fn read_context_window_text() -> Result<String, String> {
    Err("UIA context text is not supported on macOS".to_owned())
}


