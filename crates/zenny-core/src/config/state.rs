//! Typed views over the configuration document.
//!
//! [`SettingsState`] mirrors the whitelist returned by `ConfigStore::state()`
//! in the C++ implementation: only these settings cross the API boundary, and
//! absent keys stay absent instead of being materialised as defaults.

use serde::{Deserialize, Serialize};
use serde_json::{Map, Value};

/// A user-authored regex replacement rule (`settings.regexReplacements`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct RegexReplacement {
    pub pattern: String,
    pub replacement: String,
}

/// LLM provider fields accepted by [`crate::config::ConfigStore::update_llm_provider`].
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LlmProviderUpdate {
    pub endpoint: String,
    pub model: String,
    pub api_key: Option<String>,
}

/// The subset of `settings` exposed to clients, in the same whitelist order
/// as `ConfigStore::state()`.
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct SettingsState {
    #[serde(skip_serializing_if = "Option::is_none")]
    pub theme: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub language: Option<String>,
    #[serde(rename = "activeMode", skip_serializing_if = "Option::is_none")]
    pub active_mode: Option<String>,
    #[serde(rename = "triggerHotkey", skip_serializing_if = "Option::is_none")]
    pub trigger_hotkey: Option<String>,
    #[serde(rename = "revisionHotkey", skip_serializing_if = "Option::is_none")]
    pub revision_hotkey: Option<String>,
    #[serde(
        rename = "voiceControlKeywordsEnabled",
        skip_serializing_if = "Option::is_none"
    )]
    pub voice_control_keywords_enabled: Option<bool>,
    #[serde(
        rename = "voiceStopAsrKeyword",
        skip_serializing_if = "Option::is_none"
    )]
    pub voice_stop_asr_keyword: Option<String>,
    #[serde(
        rename = "voiceStopLlmKeyword",
        skip_serializing_if = "Option::is_none"
    )]
    pub voice_stop_llm_keyword: Option<String>,
    #[serde(
        rename = "voiceStopOcrLlmKeyword",
        skip_serializing_if = "Option::is_none"
    )]
    pub voice_stop_ocr_llm_keyword: Option<String>,
    #[serde(rename = "voiceSendKeyword", skip_serializing_if = "Option::is_none")]
    pub voice_send_keyword: Option<String>,
    #[serde(rename = "wakeWordEnabled", skip_serializing_if = "Option::is_none")]
    pub wake_word_enabled: Option<bool>,
    #[serde(rename = "wakeWordLanguage", skip_serializing_if = "Option::is_none")]
    pub wake_word_language: Option<String>,
    #[serde(rename = "wakeWord", skip_serializing_if = "Option::is_none")]
    pub wake_word: Option<String>,
    #[serde(
        rename = "wakeWordModelDirName",
        skip_serializing_if = "Option::is_none"
    )]
    pub wake_word_model_dir_name: Option<String>,
    #[serde(rename = "wakeWordModelUrl", skip_serializing_if = "Option::is_none")]
    pub wake_word_model_url: Option<String>,
    #[serde(rename = "useClipboard", skip_serializing_if = "Option::is_none")]
    pub use_clipboard: Option<bool>,
    #[serde(rename = "copyToClipboard", skip_serializing_if = "Option::is_none")]
    pub copy_to_clipboard: Option<bool>,
    #[serde(rename = "restoreClipboard", skip_serializing_if = "Option::is_none")]
    pub restore_clipboard: Option<bool>,
    #[serde(rename = "startMinimized", skip_serializing_if = "Option::is_none")]
    pub start_minimized: Option<bool>,
    #[serde(rename = "pasteDelayMs", skip_serializing_if = "Option::is_none")]
    pub paste_delay_ms: Option<u64>,
    #[serde(rename = "overlayOpacity", skip_serializing_if = "Option::is_none")]
    pub overlay_opacity: Option<f64>,
    #[serde(rename = "asrProviderId", skip_serializing_if = "Option::is_none")]
    pub asr_provider_id: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub hotwords: Option<Vec<String>>,
    #[serde(rename = "regexReplacements", skip_serializing_if = "Option::is_none")]
    pub regex_replacements: Option<Vec<RegexReplacement>>,
    #[serde(rename = "ttsProvider", skip_serializing_if = "Option::is_none")]
    pub tts_provider: Option<String>,
    #[serde(rename = "ttsEdgeVoice", skip_serializing_if = "Option::is_none")]
    pub tts_edge_voice: Option<String>,
    #[serde(
        rename = "ocrEnglishWordsOnly",
        skip_serializing_if = "Option::is_none"
    )]
    pub ocr_english_words_only: Option<bool>,
    #[serde(rename = "llmProviderId", skip_serializing_if = "Option::is_none")]
    pub llm_provider_id: Option<String>,
    #[serde(rename = "llmSystemPrompt", skip_serializing_if = "Option::is_none")]
    pub llm_system_prompt: Option<String>,
    #[serde(rename = "llmUserPrompt", skip_serializing_if = "Option::is_none")]
    pub llm_user_prompt: Option<String>,
}

impl SettingsState {
    /// Builds the state view from a whole configuration document.
    ///
    /// Values whose JSON type does not match the expected one are omitted. The
    /// C++ implementation forwarded them verbatim, which left every consumer
    /// to defend against malformed user files; the typed view does it once.
    pub fn from_document(document: &Value) -> Self {
        let settings = document.get("settings").and_then(Value::as_object);
        Self {
            theme: text(settings, "theme"),
            language: text(settings, "language"),
            active_mode: text(settings, "activeMode"),
            trigger_hotkey: text(settings, "triggerHotkey"),
            revision_hotkey: text(settings, "revisionHotkey"),
            voice_control_keywords_enabled: flag(settings, "voiceControlKeywordsEnabled"),
            voice_stop_asr_keyword: text(settings, "voiceStopAsrKeyword"),
            voice_stop_llm_keyword: text(settings, "voiceStopLlmKeyword"),
            voice_stop_ocr_llm_keyword: text(settings, "voiceStopOcrLlmKeyword"),
            voice_send_keyword: text(settings, "voiceSendKeyword"),
            wake_word_enabled: flag(settings, "wakeWordEnabled"),
            wake_word_language: text(settings, "wakeWordLanguage"),
            wake_word: text(settings, "wakeWord"),
            wake_word_model_dir_name: text(settings, "wakeWordModelDirName"),
            wake_word_model_url: text(settings, "wakeWordModelUrl"),
            use_clipboard: flag(settings, "useClipboard"),
            copy_to_clipboard: flag(settings, "copyToClipboard"),
            restore_clipboard: flag(settings, "restoreClipboard"),
            start_minimized: flag(settings, "startMinimized"),
            paste_delay_ms: integer(settings, "pasteDelayMs"),
            overlay_opacity: number(settings, "overlayOpacity"),
            asr_provider_id: text(settings, "asrProviderId"),
            hotwords: typed(settings, "hotwords"),
            regex_replacements: typed(settings, "regexReplacements"),
            tts_provider: text(settings, "ttsProvider"),
            tts_edge_voice: text(settings, "ttsEdgeVoice"),
            ocr_english_words_only: flag(settings, "ocrEnglishWordsOnly"),
            llm_provider_id: text(settings, "llmProviderId"),
            llm_system_prompt: text(settings, "llmSystemPrompt"),
            llm_user_prompt: text(settings, "llmUserPrompt"),
        }
    }
}

fn text(settings: Option<&Map<String, Value>>, key: &str) -> Option<String> {
    settings?.get(key)?.as_str().map(str::to_owned)
}

fn flag(settings: Option<&Map<String, Value>>, key: &str) -> Option<bool> {
    settings?.get(key)?.as_bool()
}

fn number(settings: Option<&Map<String, Value>>, key: &str) -> Option<f64> {
    settings?.get(key)?.as_f64()
}

fn integer(settings: Option<&Map<String, Value>>, key: &str) -> Option<u64> {
    settings?.get(key)?.as_u64()
}

fn typed<T: serde::de::DeserializeOwned>(
    settings: Option<&Map<String, Value>>,
    key: &str,
) -> Option<T> {
    serde_json::from_value(settings?.get(key)?.clone()).ok()
}
