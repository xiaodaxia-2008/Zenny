//! Lazily loaded Melo TTS model shared by the HTTP workers.
//!
//! Mirrors the C++ `TtsModelCache`: the model is reloaded when the directory
//! changes and requests are serialized while it runs.

use std::path::{Path, PathBuf};
use std::sync::Mutex;

use crate::tts::{MeloTts, TtsAudio};

#[derive(Default)]
pub struct TtsCache {
    current: Mutex<Option<(PathBuf, MeloTts)>>,
}

impl TtsCache {
    /// Generates float audio with the model in `model_dir`.
    pub fn synthesize_audio(
        &self,
        model_dir: &Path,
        text: &str,
        speed: f32,
    ) -> Result<TtsAudio, String> {
        self.with(model_dir, |tts| tts.synthesize_audio(text, speed))
    }

    /// Generates a mono WAV with the model in `model_dir`.
    pub fn synthesize_wav(
        &self,
        model_dir: &Path,
        text: &str,
        speed: f32,
    ) -> Result<Vec<u8>, String> {
        self.with(model_dir, |tts| tts.synthesize_wav(text, speed))
    }

    fn with<T>(
        &self,
        model_dir: &Path,
        run: impl FnOnce(&MeloTts) -> Result<T, String>,
    ) -> Result<T, String> {
        let mut current = self
            .current
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        if current.as_ref().is_none_or(|(path, _)| path != model_dir) {
            *current = Some((model_dir.to_path_buf(), MeloTts::new(model_dir)?));
        }
        run(&current.as_ref().expect("loaded above").1)
    }
}
