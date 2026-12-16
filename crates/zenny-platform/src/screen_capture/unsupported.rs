//! Placeholder for platforms whose screen capture is not ported yet.

pub fn capture_context_window() -> Result<Vec<u8>, String> {
    Err("screen capture is not supported on this platform yet".to_owned())
}
