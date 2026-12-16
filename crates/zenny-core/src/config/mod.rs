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

pub use error::ConfigError;
pub use state::{LlmProviderUpdate, RegexReplacement, SettingsState};
pub use store::ConfigStore;
pub use validate::validate_config_patch;
