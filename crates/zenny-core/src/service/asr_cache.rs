//! Lazily loaded ASR recognizer shared by the HTTP workers.
//!
//! Mirrors the C++ `ensureAsr` cache: the recognizer is rebuilt when the
//! selected provider, its preset or the hotwords change, and requests are
//! serialized while a model is loaded or used.

use std::sync::Mutex;

use serde_json::Value;

use crate::asr::{AsrConfig, AsrService};
use crate::config::ConfigStore;
use crate::service::ServiceOptions;

#[derive(Default)]
pub struct AsrCache {
    current: Mutex<Option<(String, AsrService)>>,
}

impl AsrCache {
    /// Transcribes encoded audio with the configured model, loading it first
    /// when necessary. Blocking; call it from a blocking task.
    pub fn transcribe_audio(
        &self,
        store: &ConfigStore,
        options: &ServiceOptions,
        data: &[u8],
    ) -> Result<String, String> {
        let (samples, rate) = crate::asr::decode_recognition_audio(data)?;
        self.transcribe_pcm(store, options, &samples, rate)
    }

    /// Transcribes mono 16-bit PCM, loading the recognizer when necessary.
    /// Blocking; call it from a blocking task.
    pub fn transcribe_pcm(
        &self,
        store: &ConfigStore,
        options: &ServiceOptions,
        samples: &[i16],
        rate: i32,
    ) -> Result<String, String> {
        let document = store.document();
        let config = asr_config(&document, options)?;
        let signature = serde_json::to_string(&config).map_err(|error| error.to_string())?;
        let mut current = self
            .current
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        if current
            .as_ref()
            .is_none_or(|(cached, _)| *cached != signature)
        {
            *current = Some((signature, AsrService::new(config)?));
        }
        current
            .as_ref()
            .expect("recognizer loaded above")
            .1
            .transcribe_pcm(samples, rate)
    }
}

/// Maps the configuration document onto the SenseVoice recognizer settings,
/// like `makeAsrConfig` in `src/core/asr_config.cpp`.
pub fn asr_config(document: &Value, options: &ServiceOptions) -> Result<AsrConfig, String> {
    let settings = document
        .get("settings")
        .ok_or_else(|| "settings is missing".to_owned())?;
    let id = settings
        .get("asrProviderId")
        .and_then(Value::as_str)
        .ok_or_else(|| "settings.asrProviderId is missing".to_owned())?;
    let preset = document
        .get("asrPresets")
        .and_then(Value::as_object)
        .and_then(|presets| presets.get(id))
        .ok_or_else(|| format!("unknown ASR provider: {id}"))?;
    let model_type = preset
        .get("type")
        .and_then(Value::as_str)
        .unwrap_or_default();
    if model_type != "SenseVoice" {
        return Err(format!("unsupported ASR model type: {model_type}"));
    }
    let model_dir_name = preset
        .get("modelDirName")
        .and_then(Value::as_str)
        .ok_or_else(|| "modelDirName is missing".to_owned())?;
    let files = preset.get("files").and_then(Value::as_object);
    let file = |key: &str| {
        files
            .and_then(|files| files.get(key))
            .and_then(Value::as_str)
            .unwrap_or_default()
            .to_owned()
    };
    let params = preset.get("params");
    let integer = |key: &str, default: i32| {
        params
            .and_then(|params| params.get(key))
            .and_then(Value::as_i64)
            .map(|value| value as i32)
            .unwrap_or(default)
    };
    let flag = |key: &str, default: bool| {
        params
            .and_then(|params| params.get(key))
            .and_then(Value::as_bool)
            .unwrap_or(default)
    };
    Ok(AsrConfig {
        model_dir: super::resolve_model_dir(options, model_dir_name),
        sense_voice_model: file("senseVoiceModelFile"),
        tokens: file("tokensFile"),
        language: params
            .and_then(|params| params.get("language"))
            .and_then(Value::as_str)
            .unwrap_or("auto")
            .to_owned(),
        use_itn: flag("senseVoiceUseItn", true),
        sample_rate: integer("sampleRate", 16_000),
        feature_dim: integer("featureDim", 80),
        num_threads: integer("numThreads", 2),
    })
}

#[cfg(test)]
mod tests {
    use serde_json::Value;

    use super::asr_config;
    use crate::config::DEFAULT_CONFIG_JSON;
    use crate::service::ServiceOptions;

    #[test]
    fn maps_the_shipped_sensevoice_preset() {
        let document: Value = serde_json::from_str(DEFAULT_CONFIG_JSON).unwrap();
        let options = ServiceOptions {
            root: std::path::PathBuf::from("root"),
            ..Default::default()
        };
        let config = asr_config(&document, &options).unwrap();
        assert_eq!(config.language, "zh");
        assert!(config.use_itn);
        assert_eq!(config.sample_rate, 16_000);
        assert_eq!(config.feature_dim, 80);
        assert_eq!(config.sense_voice_model, "model.int8.onnx");
        assert_eq!(config.tokens, "tokens.txt");
        assert!(
            config
                .model_dir
                .ends_with("sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17")
        );
    }

    #[test]
    fn rejects_unknown_providers() {
        let document = serde_json::json!({
            "settings": {"asrProviderId": "missing"},
            "asrPresets": {}
        });
        let error = asr_config(&document, &ServiceOptions::default()).unwrap_err();
        assert_eq!(error, "unknown ASR provider: missing");
    }
}
