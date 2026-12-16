//! Zenny platform layer.
//!
//! Mirrors the C++ layout rule documented in `AGENTS.md`: the public surface
//! lives here, and every operating-system implementation sits in its own
//! `windows`/`linux`/`macos` module. Only [`app_data_dir`]'s module declaration
//! selects a platform; no other code branches on the target.

pub mod app_data_dir;
pub mod hotkey;
pub mod overlay;
pub mod screen_capture;
pub mod selection_revision;
pub mod text_input;

pub use app_data_dir::app_data_dir;
