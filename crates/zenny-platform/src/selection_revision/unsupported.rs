//! Placeholder for platforms whose selection revision is not ported yet.

use crate::text_input::TextOutputOptions;

pub fn revise_active_selection(
    _revise: impl FnOnce(&str) -> Result<String, String>,
    _options: TextOutputOptions,
) -> Result<(), String> {
    Err("selection revision is not supported on this platform yet".to_owned())
}
