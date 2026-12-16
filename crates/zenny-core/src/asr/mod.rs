//! Offline speech recognition through sherpa-onnx.
//!
//! Ported from `src/core/asr_service.cpp` for the SenseVoice offline path.
//! The sherpa-onnx C API is reached through a small C shim
//! (`src/asr/shim.c`) so the nested configuration structs are laid out by the
//! C compiler instead of being mirrored by hand.
//!
//! When the prebuilt sherpa-onnx libraries are not found at build time the
//! module still compiles, but [`AsrService::new`] reports that support is not
//! linked in.

use std::path::PathBuf;

use crate::audio::decode_pcm16_wav;

/// Whether this build links sherpa-onnx (ASR, TTS and diarization available).
pub const fn sherpa_onnx_linked() -> bool {
    cfg!(sherpa_onnx)
}

/// The subset of the C++ `AsrConfig` needed by the offline SenseVoice path.
#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize)]
pub struct AsrConfig {
    pub model_dir: PathBuf,
    pub sense_voice_model: String,
    pub tokens: String,
    pub language: String,
    pub use_itn: bool,
    pub sample_rate: i32,
    pub feature_dim: i32,
    pub num_threads: i32,
}

/// Loaded recognizer plus the configuration it was built from.
pub struct AsrService {
    config: AsrConfig,
    #[cfg(sherpa_onnx)]
    recognizer: Recognizer,
}

#[cfg(sherpa_onnx)]
struct Recognizer(*mut std::ffi::c_void);

// The recognizer is only touched behind a Mutex; sherpa-onnx itself serializes
// work per recognizer.
#[cfg(sherpa_onnx)]
unsafe impl Send for Recognizer {}

#[cfg(sherpa_onnx)]
impl Drop for Recognizer {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { shim::zenny_sensevoice_destroy(self.0) };
        }
    }
}

#[cfg(sherpa_onnx)]
mod shim {
    #![allow(clippy::too_many_arguments)]

    use std::ffi::{c_char, c_float, c_int, c_void};

    unsafe extern "C" {
        pub fn zenny_sensevoice_create(
            model: *const c_char,
            tokens: *const c_char,
            language: *const c_char,
            use_itn: c_int,
            threads: c_int,
            sample_rate: c_int,
            feature_dim: c_int,
        ) -> *mut c_void;
        pub fn zenny_sensevoice_destroy(recognizer: *mut c_void);
        pub fn zenny_sensevoice_transcribe(
            recognizer: *mut c_void,
            samples: *const c_float,
            count: c_int,
            sample_rate: c_int,
        ) -> *mut c_char;
        pub fn zenny_free_text(text: *mut c_char);
        pub fn zenny_online_paraformer_create(
            encoder: *const c_char,
            decoder: *const c_char,
            tokens: *const c_char,
            threads: c_int,
            sample_rate: c_int,
            feature_dim: c_int,
            modeling_unit: *const c_char,
        ) -> *mut c_void;
        pub fn zenny_online_destroy(recognizer: *mut c_void);
        pub fn zenny_online_stream_create(recognizer: *mut c_void) -> *mut c_void;
        pub fn zenny_online_stream_destroy(stream: *mut c_void);
        pub fn zenny_online_accept(
            stream: *mut c_void,
            samples: *const c_float,
            count: c_int,
            sample_rate: c_int,
        );
        pub fn zenny_online_ready(recognizer: *mut c_void, stream: *mut c_void) -> c_int;
        pub fn zenny_online_decode(recognizer: *mut c_void, stream: *mut c_void);
        pub fn zenny_online_result(recognizer: *mut c_void, stream: *mut c_void) -> *mut c_char;
        pub fn zenny_online_input_finished(stream: *mut c_void);
    }
}

impl AsrService {
    /// Loads the SenseVoice model described by `config`.
    pub fn new(config: AsrConfig) -> Result<Self, String> {
        #[cfg(sherpa_onnx)]
        {
            let model = config.model_dir.join(&config.sense_voice_model);
            let tokens = config.model_dir.join(&config.tokens);
            for (label, path) in [("model", &model), ("tokens", &tokens)] {
                if !path.is_file() {
                    return Err(format!("missing ASR {label} file: {}", path.display()));
                }
            }
            let model = std::ffi::CString::new(model.to_string_lossy().as_bytes())
                .map_err(|_| "invalid ASR model path".to_owned())?;
            let tokens = std::ffi::CString::new(tokens.to_string_lossy().as_bytes())
                .map_err(|_| "invalid ASR tokens path".to_owned())?;
            let language = std::ffi::CString::new(config.language.as_bytes())
                .map_err(|_| "invalid ASR language".to_owned())?;
            let pointer = unsafe {
                shim::zenny_sensevoice_create(
                    model.as_ptr(),
                    tokens.as_ptr(),
                    language.as_ptr(),
                    i32::from(config.use_itn),
                    config.num_threads,
                    config.sample_rate,
                    config.feature_dim,
                )
            };
            if pointer.is_null() {
                return Err("failed to initialize offline recognizer".to_owned());
            }
            Ok(Self {
                config,
                recognizer: Recognizer(pointer),
            })
        }
        #[cfg(not(sherpa_onnx))]
        {
            let _ = config;
            Err("sherpa-onnx support is not linked in this build".to_owned())
        }
    }

    pub fn config(&self) -> &AsrConfig {
        &self.config
    }

    /// Transcribes mono 16-bit PCM at `rate` hertz (sherpa resamples to the
    /// model rate itself).
    pub fn transcribe_pcm(&self, samples: &[i16], rate: i32) -> Result<String, String> {
        if samples.is_empty() || !(8000..=192_000).contains(&rate) {
            return Err("audio must be non-empty, 8-192 kHz, and at most 10 minutes".to_owned());
        }
        if samples.len() > rate as usize * 600 {
            return Err("audio must be non-empty, 8-192 kHz, and at most 10 minutes".to_owned());
        }
        let floats: Vec<f32> = samples
            .iter()
            .map(|sample| f32::from(*sample) / 32_768.0)
            .collect();
        #[cfg(sherpa_onnx)]
        {
            let count = i32::try_from(floats.len()).map_err(|_| "audio is too long".to_owned())?;
            let text = unsafe {
                shim::zenny_sensevoice_transcribe(self.recognizer.0, floats.as_ptr(), count, rate)
            };
            if text.is_null() {
                return Ok(String::new());
            }
            let result = unsafe { std::ffi::CStr::from_ptr(text) }
                .to_string_lossy()
                .into_owned();
            unsafe { shim::zenny_free_text(text) };
            Ok(result)
        }
        #[cfg(not(sherpa_onnx))]
        {
            let _ = floats;
            Err("sherpa-onnx support is not linked in this build".to_owned())
        }
    }

    /// Decodes WAV or MP3 bytes and transcribes them.
    pub fn transcribe_audio(&self, data: &[u8]) -> Result<String, String> {
        let (samples, rate) = decode_recognition_audio(data)?;
        self.transcribe_pcm(&samples, rate)
    }
}

/// Decodes the formats the Rust build understands: PCM16 WAV first (exact
/// passthrough), then every container/codec enabled for Symphonia (MP3,
/// OGG/Vorbis, FLAC, AAC/M4A, ALAC, …), replacing the C++ FFmpeg fallback.
pub fn decode_recognition_audio(data: &[u8]) -> Result<(Vec<i16>, i32), String> {
    if let Ok(wav) = decode_pcm16_wav(data) {
        let (pairs, _) = wav.data.as_chunks::<2>();
        let samples = pairs.iter().map(|pair| i16::from_le_bytes(*pair)).collect();
        return Ok((samples, wav.sample_rate as i32));
    }
    if let Ok(samples) = crate::audio::mp3::decode_to_pcm16(data, 16_000) {
        return Ok((samples, 16_000));
    }
    Err("unsupported audio format".to_owned())
}

/// Configuration for the streaming (online) Paraformer recognizer.
#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize)]
pub struct StreamingConfig {
    pub model_dir: PathBuf,
    pub encoder: String,
    pub decoder: String,
    pub tokens: String,
    pub sample_rate: i32,
    pub feature_dim: i32,
    pub num_threads: i32,
    pub modeling_unit: String,
}

/// One active streaming session; dropping it cancels the session.
pub struct StreamingAsr {
    #[cfg(sherpa_onnx)]
    recognizer: OnlineRecognizer,
    #[cfg(sherpa_onnx)]
    stream: OnlineStream,
    stream_rate: i32,
    stream_samples: u64,
    max_samples: Option<u64>,
}

#[cfg(sherpa_onnx)]
struct OnlineRecognizer(*mut std::ffi::c_void);

#[cfg(sherpa_onnx)]
unsafe impl Send for OnlineRecognizer {}

#[cfg(sherpa_onnx)]
impl Drop for OnlineRecognizer {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { shim::zenny_online_destroy(self.0) };
        }
    }
}

#[cfg(sherpa_onnx)]
struct OnlineStream(*mut std::ffi::c_void);

#[cfg(sherpa_onnx)]
unsafe impl Send for OnlineStream {}

#[cfg(sherpa_onnx)]
impl Drop for OnlineStream {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { shim::zenny_online_stream_destroy(self.0) };
        }
    }
}

impl StreamingAsr {
    /// Loads the online Paraformer model and opens one stream.
    pub fn start(
        config: &StreamingConfig,
        max_duration: Option<std::time::Duration>,
    ) -> Result<Self, String> {
        #[cfg(sherpa_onnx)]
        {
            let encoder = config.model_dir.join(&config.encoder);
            let decoder = config.model_dir.join(&config.decoder);
            let tokens = config.model_dir.join(&config.tokens);
            for (label, path) in [
                ("encoderFile", &encoder),
                ("decoderFile", &decoder),
                ("tokensFile", &tokens),
            ] {
                if !path.is_file() {
                    return Err(format!(
                        "missing ASR model file {label}: {}",
                        path.display()
                    ));
                }
            }
            let to_c = |path: &std::path::Path| {
                std::ffi::CString::new(path.to_string_lossy().as_bytes())
                    .map_err(|_| "invalid ASR model path".to_owned())
            };
            let encoder = to_c(&encoder)?;
            let decoder = to_c(&decoder)?;
            let tokens = to_c(&tokens)?;
            let modeling_unit = std::ffi::CString::new(config.modeling_unit.as_bytes())
                .map_err(|_| "invalid ASR modeling unit".to_owned())?;
            let pointer = unsafe {
                shim::zenny_online_paraformer_create(
                    encoder.as_ptr(),
                    decoder.as_ptr(),
                    tokens.as_ptr(),
                    config.num_threads.max(1),
                    config.sample_rate,
                    config.feature_dim,
                    modeling_unit.as_ptr(),
                )
            };
            if pointer.is_null() {
                return Err("failed to initialize Paraformer recognizer".to_owned());
            }
            let recognizer = OnlineRecognizer(pointer);
            let stream = OnlineStream(unsafe { shim::zenny_online_stream_create(recognizer.0) });
            if stream.0.is_null() {
                return Err("failed to create ASR stream".to_owned());
            }
            Ok(Self {
                recognizer,
                stream,
                stream_rate: 0,
                stream_samples: 0,
                max_samples: max_duration
                    .map(|duration| config.sample_rate.max(0) as u64 * duration.as_secs()),
            })
        }
        #[cfg(not(sherpa_onnx))]
        {
            let _ = (config, max_duration);
            Err("sherpa-onnx support is not linked in this build".to_owned())
        }
    }

    /// Accepts a chunk of 16 kHz mono PCM16 and returns the partial text.
    pub fn accept(&mut self, pcm: &[u8]) -> Result<String, String> {
        if pcm.is_empty() || !pcm.len().is_multiple_of(2) || pcm.len() > 16000 * 2 * 30 {
            return Err("stream chunk must be 16 kHz mono PCM16 and at most 30 seconds".to_owned());
        }
        let samples: Vec<i16> = pcm
            .as_chunks::<2>()
            .0
            .iter()
            .map(|pair| i16::from_le_bytes(*pair))
            .collect();
        self.accept_samples(&samples, 16_000)
    }

    /// Accepts mono samples at `rate` (8-192 kHz) and returns the partial text.
    pub fn accept_samples(&mut self, samples: &[i16], rate: i32) -> Result<String, String> {
        if !(8000..=192_000).contains(&rate) || samples.is_empty() {
            return Err("invalid streaming PCM format".to_owned());
        }
        if samples.len() > rate as usize * 30 {
            return Err("stream chunk exceeds 30 seconds".to_owned());
        }
        if self.stream_rate != 0 && self.stream_rate != rate {
            return Err("PCM format changed during ASR session".to_owned());
        }
        if self
            .max_samples
            .is_some_and(|max| self.stream_samples + samples.len() as u64 > max)
        {
            return Err("stream exceeds 10 minutes".to_owned());
        }
        let floats: Vec<f32> = samples
            .iter()
            .map(|sample| f32::from(*sample) / 32_768.0)
            .collect();
        #[cfg(sherpa_onnx)]
        {
            unsafe {
                shim::zenny_online_accept(
                    self.stream.0,
                    floats.as_ptr(),
                    floats.len() as i32,
                    rate,
                );
            }
            self.stream_rate = rate;
            self.stream_samples += samples.len() as u64;
            Ok(self.decode_ready())
        }
        #[cfg(not(sherpa_onnx))]
        {
            let _ = (floats, rate);
            Err("sherpa-onnx support is not linked in this build".to_owned())
        }
    }

    /// Flushes the lookahead window with trailing silence and returns the
    /// final text, ending the session.
    pub fn finish(self) -> Result<String, String> {
        #[cfg(sherpa_onnx)]
        {
            let mut this = self;
            let rate = if this.stream_rate > 0 {
                this.stream_rate
            } else {
                16_000
            };
            // Feed one second of trailing silence so streaming models flush
            // their lookahead window and do not drop the final syllable.
            let silence = vec![0.0f32; rate as usize];
            unsafe {
                shim::zenny_online_accept(
                    this.stream.0,
                    silence.as_ptr(),
                    silence.len() as i32,
                    rate,
                );
                shim::zenny_online_input_finished(this.stream.0);
            }
            Ok(this.decode_ready())
        }
        #[cfg(not(sherpa_onnx))]
        {
            Err("sherpa-onnx support is not linked in this build".to_owned())
        }
    }

    #[cfg(sherpa_onnx)]
    fn decode_ready(&mut self) -> String {
        unsafe {
            while shim::zenny_online_ready(self.recognizer.0, self.stream.0) != 0 {
                shim::zenny_online_decode(self.recognizer.0, self.stream.0);
            }
            let text = shim::zenny_online_result(self.recognizer.0, self.stream.0);
            if text.is_null() {
                return String::new();
            }
            let result = std::ffi::CStr::from_ptr(text)
                .to_string_lossy()
                .into_owned();
            shim::zenny_free_text(text);
            result
        }
    }
}

#[cfg(test)]
mod tests {
    use super::decode_recognition_audio;
    use crate::audio::encode_pcm16_wav;

    #[test]
    fn decodes_pcm16_wav() {
        let pcm: Vec<u8> = (0..160)
            .flat_map(|index| ((index * 10) as i16).to_le_bytes())
            .collect();
        let wav = encode_pcm16_wav(&pcm, 16_000, 1).unwrap();
        let (samples, rate) = decode_recognition_audio(&wav).unwrap();
        assert_eq!(rate, 16_000);
        assert_eq!(samples.len(), 160);
        assert_eq!(samples[1], 10);
    }

    #[test]
    fn rejects_unknown_audio() {
        assert_eq!(
            decode_recognition_audio(b"definitely not audio").unwrap_err(),
            "unsupported audio format"
        );
    }

    /// End-to-end check against the real model and the Edge TTS service:
    /// synthesize known speech, then transcribe it.
    ///
    /// ```text
    /// SHERPA_ONNX_LIB_DIR=... cargo test -p zenny-core --lib \
    ///     transcribes_synthesized_speech -- --ignored --nocapture
    /// ```
    /// Streaming end-to-end check with the real Paraformer model and Edge TTS.
    ///
    /// ```text
    /// SHERPA_ONNX_LIB_DIR=... cargo test -p zenny-core --lib \
    ///     streams_synthesized_speech -- --ignored --nocapture
    /// ```
    #[cfg(sherpa_onnx)]
    #[tokio::test]
    #[ignore = "needs the streaming Paraformer model and network access"]
    async fn streams_synthesized_speech() {
        let model_dir = zenny_platform::app_data_dir()
            .join("models")
            .join("sherpa-onnx-streaming-paraformer-bilingual-zh-en-punct-int8");
        assert!(
            model_dir.is_dir(),
            "install the streaming model at {}",
            model_dir.display()
        );
        let mp3 = crate::tts::synthesize("今天天气很好", "zh-CN-XiaoxiaoNeural", 1.0)
            .await
            .expect("edge tts synthesizes");
        let pcm = crate::audio::mp3::decode_mp3_to_pcm16(&mp3, 16_000).expect("mp3 decodes");
        let config = super::StreamingConfig {
            model_dir,
            encoder: "encoder.int8.onnx".to_owned(),
            decoder: "decoder.int8.onnx".to_owned(),
            tokens: "tokens.txt".to_owned(),
            sample_rate: 16_000,
            feature_dim: 80,
            num_threads: 2,
            modeling_unit: "cjkchar".to_owned(),
        };
        let mut recognizer = super::StreamingAsr::start(&config, None).expect("recognizer loads");
        let bytes: Vec<u8> = pcm.iter().flat_map(|sample| sample.to_le_bytes()).collect();
        for chunk in bytes.chunks(3200) {
            recognizer.accept(chunk).expect("chunk accepted");
        }
        let text = recognizer.finish().expect("stream finishes");
        println!("streamed: {text}");
        assert!(!text.trim().is_empty());
    }

    #[cfg(sherpa_onnx)]
    #[tokio::test]
    #[ignore = "needs the SenseVoice model and network access"]
    async fn transcribes_synthesized_speech() {
        let model_dir = zenny_platform::app_data_dir()
            .join("models")
            .join("sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17");
        assert!(
            model_dir.is_dir(),
            "install the SenseVoice model at {}",
            model_dir.display()
        );
        let service = super::AsrService::new(super::AsrConfig {
            model_dir,
            sense_voice_model: "model.int8.onnx".to_owned(),
            tokens: "tokens.txt".to_owned(),
            language: "zh".to_owned(),
            use_itn: true,
            sample_rate: 16_000,
            feature_dim: 80,
            num_threads: 2,
        })
        .expect("recognizer loads");
        let mp3 = crate::tts::synthesize(
            "你好，世界。这是 Rust 移植测试。",
            "zh-CN-XiaoxiaoNeural",
            1.0,
        )
        .await
        .expect("edge tts synthesizes");
        let text = service.transcribe_audio(&mp3).expect("transcription");
        println!("transcribed: {text}");
        assert!(!text.trim().is_empty());
    }
}
