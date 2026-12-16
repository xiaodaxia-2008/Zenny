//! The configuration store, ported from `src/core/config_store.cpp`.
//!
//! The store owns two documents: the shipped defaults and the effective
//! configuration (defaults with the user's document merged over them). It
//! writes atomically through a sibling `.tmp` file followed by a rename, which
//! on Windows is `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` like the C++ helper.

use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, MutexGuard};

use serde_json::{Map, Value};

use super::error::ConfigError;
use super::merge::{merge_document as merge_values, merge_patch};
use super::state::{LlmProviderUpdate, SettingsState};
use super::validate::validate_config_patch;

/// Endpoints that moved: the old addresses still answer, the new ones are the
/// ones to use (https://opencode.ai/docs/console/harnesses/).
const MOVED_ENDPOINTS: [(&str, &str); 2] = [
    (
        "https://opencode.ai/zen/go/v1/chat/completions",
        "https://opencode.ai/inference/go/openai/v1/chat/completions",
    ),
    (
        "https://opencode.ai/zen/v1/chat/completions",
        "https://opencode.ai/inference/openai/v1/chat/completions",
    ),
];

struct Inner {
    defaults: Value,
    config: Value,
}

/// Thread-safe configuration document with defaults, merge and persistence.
pub struct ConfigStore {
    /// `None` means the defaults were supplied in memory and [`ConfigStore::load`]
    /// must not read them from disk.
    defaults_path: Option<PathBuf>,
    user_path: PathBuf,
    inner: Mutex<Inner>,
}

impl ConfigStore {
    /// Reads defaults from `defaults_path` and the user document from `user_path`.
    pub fn from_files(defaults_path: impl Into<PathBuf>, user_path: impl Into<PathBuf>) -> Self {
        Self {
            defaults_path: Some(defaults_path.into()),
            user_path: user_path.into(),
            inner: Mutex::new(Inner {
                defaults: Value::Object(Map::new()),
                config: Value::Object(Map::new()),
            }),
        }
    }

    /// Uses `defaults` directly (embedded config) and `user_path` for the user document.
    pub fn from_defaults(defaults: Value, user_path: impl Into<PathBuf>) -> Self {
        Self {
            defaults_path: None,
            user_path: user_path.into(),
            inner: Mutex::new(Inner {
                defaults,
                config: Value::Object(Map::new()),
            }),
        }
    }

    /// Loads defaults and merges the user document over them.
    ///
    /// Like the C++ store, the effective document is empty until this is
    /// called, even when defaults were supplied in memory.
    pub fn load(&self) -> Result<(), ConfigError> {
        let mut inner = self.lock();
        if let Some(path) = &self.defaults_path {
            let text = fs::read_to_string(path).map_err(|_| {
                ConfigError::Message(format!("cannot open defaults file: {}", path.display()))
            })?;
            inner.defaults = serde_json::from_str(&text)?;
        }
        let mut config = inner.defaults.clone();
        // A missing user document is normal on first start; an unreadable one
        // is silently ignored exactly like the C++ `if (user)` check.
        if let Ok(text) = fs::read_to_string(&self.user_path) {
            let user: Value = serde_json::from_str(&text)?;
            merge_patch(&mut config, &user);
        }
        migrate_moved_endpoints(&mut config);
        inner.config = config;
        Ok(())
    }

    /// Writes the effective document to the user path.
    pub fn save(&self) -> Result<(), ConfigError> {
        let inner = self.lock();
        self.save_locked(&inner.config)
    }

    /// The effective configuration document.
    pub fn document(&self) -> Value {
        self.lock().config.clone()
    }

    /// The shipped defaults.
    pub fn defaults(&self) -> Value {
        self.lock().defaults.clone()
    }

    /// Replaces the effective document, persisting it first.
    pub fn replace_document(&self, document: Value) -> Result<(), ConfigError> {
        if !document.is_object() {
            return Err(ConfigError::Message(
                "configuration document must be an object".to_owned(),
            ));
        }
        let mut inner = self.lock();
        self.save_locked(&document)?;
        inner.config = document;
        Ok(())
    }

    /// Three-way merges `document` (local edit) against `baseline` into the
    /// current configuration, resolving non-overlapping changes.
    pub fn merge_document(&self, baseline: &Value, document: &Value) -> Result<Value, ConfigError> {
        if !baseline.is_object() || !document.is_object() {
            return Err(ConfigError::Message(
                "configuration document must be an object".to_owned(),
            ));
        }
        let mut inner = self.lock();
        let merged = merge_values(Some(baseline), Some(document), Some(&inner.config), "")?
            .unwrap_or_else(|| Value::Object(Map::new()));
        self.save_locked(&merged)?;
        inner.config = merged.clone();
        Ok(merged)
    }

    /// The settings subset exposed to clients.
    pub fn state(&self) -> SettingsState {
        SettingsState::from_document(&self.lock().config)
    }

    /// The configured trigger hotkey, or an empty string.
    pub fn trigger_hotkey(&self) -> String {
        self.lock()
            .config
            .get("settings")
            .and_then(|settings| settings.get("triggerHotkey"))
            .and_then(Value::as_str)
            .unwrap_or_default()
            .to_owned()
    }

    /// Validates and applies a settings patch, persisting the result.
    pub fn apply_patch(&self, patch: &Value) -> Result<(), ConfigError> {
        validate_config_patch(patch)?;
        let patch = patch.as_object().ok_or_else(|| {
            ConfigError::Message("update_config requires a non-empty object".to_owned())
        })?;
        let mut inner = self.lock();
        if let Some(id) = patch.get("asrProviderId").and_then(Value::as_str) {
            let known = inner
                .config
                .get("asrPresets")
                .and_then(Value::as_object)
                .is_some_and(|presets| presets.contains_key(id));
            if !known {
                return Err(ConfigError::Message("unknown ASR provider".to_owned()));
            }
        }
        if let Some(id) = patch.get("llmProviderId").and_then(Value::as_str) {
            let known = inner
                .config
                .get("llmPresets")
                .and_then(Value::as_object)
                .is_some_and(|presets| presets.contains_key(id));
            if !known {
                return Err(ConfigError::Message("unknown LLM provider".to_owned()));
            }
        }
        let mut next = inner.config.clone();
        let settings = next
            .get_mut("settings")
            .and_then(Value::as_object_mut)
            .ok_or_else(|| ConfigError::Message("settings must be an object".to_owned()))?;
        for (key, value) in patch {
            settings.insert(key.clone(), value.clone());
        }
        self.save_locked(&next)?;
        inner.config = next;
        Ok(())
    }

    /// Updates the active LLM provider's endpoint, model and (optionally) API key.
    pub fn update_llm_provider(&self, update: &LlmProviderUpdate) -> Result<(), ConfigError> {
        let endpoint_valid = (update.endpoint.starts_with("https://")
            || update.endpoint.starts_with("http://"))
            && update.endpoint.len() <= 2048
            && !update.endpoint.contains([' ', '\t', '\r', '\n']);
        let model_valid = !update.model.is_empty() && update.model.len() <= 256;
        let api_key_valid = update
            .api_key
            .as_deref()
            .is_none_or(|key| key.len() <= 4096 && !key.contains(['\r', '\n']));
        if !(endpoint_valid && model_valid && api_key_valid) {
            return Err(ConfigError::Message(
                "invalid LLM provider settings".to_owned(),
            ));
        }
        let mut inner = self.lock();
        let mut document = inner.config.clone();
        let id = document
            .get("settings")
            .and_then(|settings| settings.get("llmProviderId"))
            .and_then(Value::as_str)
            .ok_or_else(|| ConfigError::Message("settings.llmProviderId is missing".to_owned()))?
            .to_owned();
        let provider = document
            .get_mut("llmPresets")
            .and_then(Value::as_object_mut)
            .and_then(|presets| presets.get_mut(&id))
            .and_then(Value::as_object_mut)
            .ok_or_else(|| ConfigError::Message(format!("unknown LLM provider: {id}")))?;
        provider.insert(
            "endpoint".to_owned(),
            Value::String(update.endpoint.clone()),
        );
        provider.insert(
            "currentModel".to_owned(),
            Value::String(update.model.clone()),
        );
        if let Some(api_key) = &update.api_key {
            provider.insert("apiKey".to_owned(), Value::String(api_key.clone()));
        }
        self.save_locked(&document)?;
        inner.config = document;
        Ok(())
    }

    /// Restores the defaults, persisting them.
    pub fn reset(&self) -> Result<(), ConfigError> {
        let mut inner = self.lock();
        let defaults = inner.defaults.clone();
        self.save_locked(&defaults)?;
        inner.config = defaults;
        Ok(())
    }

    fn save_locked(&self, config: &Value) -> Result<(), ConfigError> {
        if let Some(parent) = self.user_path.parent()
            && !parent.as_os_str().is_empty()
        {
            fs::create_dir_all(parent)?;
        }
        let mut temporary = self.user_path.as_os_str().to_owned();
        temporary.push(".tmp");
        let temporary = PathBuf::from(temporary);
        let serialized = serde_json::to_string_pretty(config)?;
        {
            let mut output = fs::File::create(&temporary).map_err(|_| {
                ConfigError::Message("cannot write temporary config file".to_owned())
            })?;
            output.write_all(serialized.as_bytes()).map_err(|_| {
                ConfigError::Message("failed to write temporary config file".to_owned())
            })?;
            output.flush().map_err(|_| {
                ConfigError::Message("failed to write temporary config file".to_owned())
            })?;
            output.sync_all()?;
        }
        fs::rename(&temporary, &self.user_path)
            .map_err(|error| ConfigError::Message(error.to_string()))?;
        Ok(())
    }

    fn lock(&self) -> MutexGuard<'_, Inner> {
        self.inner
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner())
    }
}

/// Follows the LLM endpoints that moved, keeping old saved settings working.
fn migrate_moved_endpoints(config: &mut Value) {
    let Some(providers) = config.get_mut("llmPresets").and_then(Value::as_object_mut) else {
        return;
    };
    for provider in providers.values_mut() {
        let Some(provider) = provider.as_object_mut() else {
            continue;
        };
        let Some(endpoint) = provider
            .get_mut("endpoint")
            .filter(|value| value.is_string())
        else {
            continue;
        };
        let current = endpoint.as_str().unwrap_or_default();
        if let Some((_, moved)) = MOVED_ENDPOINTS.iter().find(|(from, _)| *from == current) {
            *endpoint = Value::String((*moved).to_owned());
        }
    }
}

/// Whether `path` exists; kept for tests and callers that probe the user file.
pub fn user_config_exists(path: &Path) -> bool {
    path.is_file()
}
