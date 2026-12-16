//! Validation of settings patches, ported from `validateConfigPatch` in
//! `src/core/config_api.cpp`.
//!
//! Error strings match the C++ implementation because the headless API exposes
//! them to clients. One deliberate difference: regex syntax is checked with the
//! `regex` crate instead of `std::regex`'s ECMAScript grammar, so a pattern that
//! only works with ECMAScript lookaround is rejected here.

use serde_json::Value;

use super::error::ConfigError;

/// Validates a patch destined for `settings`.
///
/// The patch must be a non-empty object and every key must be one the API
/// exposes, with a value of the documented type and range.
pub fn validate_config_patch(patch: &Value) -> Result<(), ConfigError> {
    let Some(object) = patch.as_object() else {
        return Err(fail("update_config requires a non-empty object"));
    };
    if object.is_empty() {
        return Err(fail("update_config requires a non-empty object"));
    }
    for (key, value) in object {
        match key.as_str() {
            "language" | "theme" | "activeMode" => {
                let Some(text) = value.as_str() else {
                    return Err(fail(format!("{key} must be a string")));
                };
                let allowed: &[&str] = match key.as_str() {
                    "language" => &["system", "zh", "en"],
                    "theme" => &["system", "light", "dark"],
                    _ => &["asr_only", "asr_llm", "asr_llm_ocr"],
                };
                if !allowed.contains(&text) {
                    return Err(fail(format!("{key} is not supported")));
                }
            }
            "asrProviderId" | "llmProviderId" => {
                if value.as_str().is_none_or(str::is_empty) {
                    return Err(fail(format!("{key} must be a non-empty string")));
                }
            }
            "llmSystemPrompt" | "llmUserPrompt" => {
                let valid = value
                    .as_str()
                    .is_some_and(|text| text.len() <= 16_000 && !text.contains('\0'));
                if !valid {
                    return Err(fail(format!(
                        "{key} must be a string of at most 16000 bytes without null characters"
                    )));
                }
            }
            "hotwords" => {
                let Some(words) = value.as_array() else {
                    return Err(fail("hotwords must be an array of at most 1000 strings"));
                };
                if words.len() > 1000 {
                    return Err(fail("hotwords must be an array of at most 1000 strings"));
                }
                for word in words {
                    let valid = word
                        .as_str()
                        .is_some_and(|word| word.len() <= 256 && !word.contains(['\r', '\n']));
                    if !valid {
                        return Err(fail(
                            "each hotword must be a single-line string of at most 256 bytes",
                        ));
                    }
                }
            }
            "regexReplacements" => {
                let Some(rules) = value.as_array() else {
                    return Err(fail(
                        "regexReplacements must be an array of at most 200 rules",
                    ));
                };
                if rules.len() > 200 {
                    return Err(fail(
                        "regexReplacements must be an array of at most 200 rules",
                    ));
                }
                for rule in rules {
                    let pair = rule.as_object().and_then(|rule| {
                        Some((
                            rule.get("pattern")?.as_str()?,
                            rule.get("replacement")?.as_str()?,
                        ))
                    });
                    let Some((pattern, replacement)) = pair else {
                        return Err(fail(
                            "each regex replacement rule must have string pattern and replacement",
                        ));
                    };
                    if pattern.is_empty() || pattern.len() > 512 || replacement.len() > 512 {
                        return Err(fail(
                            "regex pattern must be 1..512 bytes and replacement at most 512 bytes",
                        ));
                    }
                    if let Err(error) = regex::Regex::new(pattern) {
                        return Err(fail(format!("invalid regex '{pattern}': {error}")));
                    }
                }
            }
            "ttsProvider" => {
                if !matches!(value.as_str(), Some("edge" | "melo")) {
                    return Err(fail("ttsProvider must be edge or melo"));
                }
            }
            "ttsEdgeVoice" => {
                let valid = value.as_str().is_some_and(|voice| {
                    !voice.is_empty() && voice.len() <= 128 && !voice.contains(['\r', '\n'])
                });
                if !valid {
                    return Err(fail(
                        "ttsEdgeVoice must be a non-empty single-line string of at most 128 bytes",
                    ));
                }
            }
            "wakeWordLanguage" => {
                if !matches!(value.as_str(), Some("zh" | "en")) {
                    return Err(fail("wakeWordLanguage must be 'zh' or 'en'"));
                }
            }
            "triggerHotkey"
            | "revisionHotkey"
            | "voiceStopAsrKeyword"
            | "voiceStopLlmKeyword"
            | "voiceStopOcrLlmKeyword"
            | "voiceSendKeyword"
            | "wakeWord"
            | "wakeWordModelDirName"
            | "wakeWordModelUrl" => {
                if !value.is_string() {
                    return Err(fail(format!("{key} must be a string")));
                }
            }
            "useClipboard"
            | "copyToClipboard"
            | "restoreClipboard"
            | "startMinimized"
            | "ocrEnglishWordsOnly"
            | "voiceControlKeywordsEnabled"
            | "wakeWordEnabled" => {
                if !value.is_boolean() {
                    return Err(fail(format!("{key} must be boolean")));
                }
            }
            "pasteDelayMs" => {
                let valid = value
                    .as_i64()
                    .is_some_and(|delay| (0..=5000).contains(&delay))
                    || value.as_u64().is_some_and(|delay| delay <= 5000);
                if !valid {
                    return Err(fail("pasteDelayMs must be an integer between 0 and 5000"));
                }
            }
            "overlayOpacity" => {
                let Some(opacity) = value.as_f64() else {
                    return Err(fail("overlayOpacity must be a number"));
                };
                if !opacity.is_finite() || !(0.1..=1.0).contains(&opacity) {
                    return Err(fail("overlayOpacity must be between 0.1 and 1.0"));
                }
            }
            _ => return Err(fail(format!("configuration field is not exposed: {key}"))),
        }
    }
    Ok(())
}

fn fail(message: impl Into<String>) -> ConfigError {
    ConfigError::Message(message.into())
}
