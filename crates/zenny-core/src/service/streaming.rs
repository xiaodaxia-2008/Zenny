//! Streaming transcription session shared by the HTTP workers.
//!
//! One online recognizer session at a time, mirroring the C++
//! `asrService->startStream()/acceptStream()/finishStream()/cancelStream()`
//! contract and its 10 minute / 30 second limits.

use std::sync::Mutex;
use std::time::Duration;

use serde_json::Value;

use crate::asr::{StreamingAsr, StreamingConfig};
use crate::config::ConfigStore;
use crate::service::ServiceOptions;

#[derive(Default)]
pub struct StreamingCache {
    session: Mutex<Option<Session>>,
}

struct Session {
    recognizer: StreamingAsr,
    bytes: usize,
}

impl StreamingCache {
    /// Opens a session for the configured streaming model.
    pub fn start(&self, store: &ConfigStore, options: &ServiceOptions) -> Result<(), String> {
        let document = store.document();
        let config = streaming_config(&document, options)?;
        let mut session = self.lock();
        if session.is_some() {
            return Err("a streaming session is already active".to_owned());
        }
        let recognizer = StreamingAsr::start(&config, Some(Duration::from_secs(600)))?;
        *session = Some(Session {
            recognizer,
            bytes: 0,
        });
        Ok(())
    }

    /// Feeds 16 kHz mono PCM16 and returns the partial text.
    pub fn accept(&self, pcm: &[u8]) -> Result<String, String> {
        let mut guard = self.lock();
        let session = guard
            .as_mut()
            .ok_or_else(|| "no active streaming session".to_owned())?;
        if pcm.is_empty() || !pcm.len().is_multiple_of(2) || pcm.len() > 16000 * 2 * 30 {
            return Err("stream chunk must be 16 kHz mono PCM16 and at most 30 seconds".to_owned());
        }
        if session.bytes + pcm.len() > 16000 * 2 * 60 * 10 {
            return Err("stream exceeds 10 minutes".to_owned());
        }
        let text = session.recognizer.accept(pcm)?;
        session.bytes += pcm.len();
        Ok(text)
    }

    /// Finalizes the session and returns the final text.
    pub fn finish(&self) -> Result<String, String> {
        let session = self
            .lock()
            .take()
            .ok_or_else(|| "no active streaming session".to_owned())?;
        session.recognizer.finish()
    }

    /// Drops the session without decoding the remainder.
    pub fn cancel(&self) -> Result<(), String> {
        self.lock()
            .take()
            .ok_or_else(|| "no active streaming session".to_owned())?;
        Ok(())
    }

    fn lock(&self) -> std::sync::MutexGuard<'_, Option<Session>> {
        self.session
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner())
    }
}

fn streaming_config(document: &Value, options: &ServiceOptions) -> Result<StreamingConfig, String> {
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
    if model_type != "StreamingParaformer" {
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
    Ok(StreamingConfig {
        model_dir: super::resolve_model_dir(options, model_dir_name),
        encoder: file("encoderFile"),
        decoder: file("decoderFile"),
        tokens: file("tokensFile"),
        sample_rate: integer("sampleRate", 16_000),
        feature_dim: integer("featureDim", 80),
        num_threads: integer("numThreads", 2),
        modeling_unit: params
            .and_then(|params| params.get("modelingUnit"))
            .and_then(Value::as_str)
            .unwrap_or("cjkchar")
            .to_owned(),
    })
}

#[cfg(test)]
mod tests {
    use serde_json::Value;

    use super::streaming_config;
    use crate::config::DEFAULT_CONFIG_JSON;
    use crate::service::ServiceOptions;

    #[test]
    fn maps_the_streaming_paraformer_preset() {
        let mut document: Value = serde_json::from_str(DEFAULT_CONFIG_JSON).unwrap();
        document["settings"]["asrProviderId"] =
            Value::String("streaming-paraformer-bilingual-zh-en-punct-int8".to_owned());
        let options = ServiceOptions {
            root: std::path::PathBuf::from("root"),
            ..Default::default()
        };
        let config = streaming_config(&document, &options).unwrap();
        assert_eq!(config.encoder, "encoder.int8.onnx");
        assert_eq!(config.decoder, "decoder.int8.onnx");
        assert_eq!(config.tokens, "tokens.txt");
        assert_eq!(config.sample_rate, 16_000);
        assert_eq!(config.modeling_unit, "cjkchar");
    }

    #[test]
    fn rejects_non_streaming_models() {
        let document: Value = serde_json::from_str(DEFAULT_CONFIG_JSON).unwrap();
        let error = streaming_config(&document, &ServiceOptions::default()).unwrap_err();
        assert_eq!(error, "unsupported ASR model type: SenseVoice");
    }
}
