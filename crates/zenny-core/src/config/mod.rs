//! Configuration document handling.
//!
//! Ported from `src/core/config_store.cpp` and `src/core/config_api.cpp`. The
//! document stays a freely shaped JSON object (users edit it by hand and old
//! versions may have written keys this build does not know), so the store
//! keeps [`serde_json::Value`] as the source of truth and exposes typed views
//! on top of it.

pub mod error;
pub mod merge;
pub mod state;
pub mod store;
pub mod validate;

/// The shipped default configuration, embedded at build time like the C++
/// `kDefaultConfigJson` generated from the same file.
pub const DEFAULT_CONFIG_JSON: &str = include_str!(concat!(
    env!("CARGO_MANIFEST_DIR"),
    "/../../resources/misc/config.json"
));

pub use error::ConfigError;
pub use state::{LlmProviderUpdate, RegexReplacement, SettingsState};
pub use store::ConfigStore;
pub use validate::validate_config_patch;
