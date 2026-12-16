use std::io;

use thiserror::Error;

/// Errors reported by the configuration store.
///
/// The C++ implementation reports every failure as a plain string, and the
/// headless HTTP API forwards those strings to clients, so [`ConfigError::Message`]
/// keeps the exact wording where compatibility matters.
#[derive(Debug, Error)]
pub enum ConfigError {
    /// Free-form error carrying the same text the C++ implementation reports.
    #[error("{0}")]
    Message(String),
    #[error(transparent)]
    Io(#[from] io::Error),
    #[error(transparent)]
    Json(#[from] serde_json::Error),
}

impl From<String> for ConfigError {
    fn from(message: String) -> Self {
        Self::Message(message)
    }
}

impl From<&str> for ConfigError {
    fn from(message: &str) -> Self {
        Self::Message(message.to_owned())
    }
}
