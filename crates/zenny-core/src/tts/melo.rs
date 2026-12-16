//! Melo TTS through the sherpa-onnx offline TTS API, ported from
//! `src/core/tts_service.cpp`.

use std::path::{Path, PathBuf};

/// Synthesized speech: mono float samples and their rate.
#[derive(Debug, Clone, PartialEq)]
pub struct TtsAudio {
    pub samples: Vec<f32>,
    pub sample_rate: i32,
}

/// A loaded Melo voice model.
pub struct MeloTts {
    model_dir: PathBuf,
    #[cfg(sherpa_onnx)]
    tts: OfflineTts,
}

#[cfg(sherpa_onnx)]
struct OfflineTts(*mut std::ffi::c_void);

#[cfg(sherpa_onnx)]
unsafe impl Send for OfflineTts {}

#[cfg(sherpa_onnx)]
impl Drop for OfflineTts {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { shim::zenny_tts_destroy(self.0) };
        }
    }
}

#[cfg(sherpa_onnx)]
mod shim {
    use std::ffi::{c_char, c_float, c_int, c_void};

    unsafe extern "C" {
        pub fn zenny_tts_create(
            model: *const c_char,
            tokens: *const c_char,
            lexicon: *const c_char,
            rule_fsts: *const c_char,
            threads: c_int,
        ) -> *mut c_void;
        pub fn zenny_tts_destroy(tts: *mut c_void);
        pub fn zenny_tts_generate(
            tts: *mut c_void,
            text: *const c_char,
            speed: c_float,
            silence_scale: c_float,
            out_count: *mut c_int,
            out_sample_rate: *mut c_int,
        ) -> *mut c_float;
        pub fn zenny_tts_free_audio(samples: *mut c_float);
    }
}

impl MeloTts {
    /// Loads `model.onnx` and `tokens.txt` from `model_dir`, plus optional
    /// `lexicon.txt` and text-normalization FSTs.
    pub fn new(model_dir: &Path) -> Result<Self, String> {
        #[cfg(sherpa_onnx)]
        {
            let model = model_dir.join("model.onnx");
            let tokens = model_dir.join("tokens.txt");
            if !model.is_file() || !tokens.is_file() {
                return Err(format!(
                    "MeloTTS model not installed at {}",
                    model_dir.display()
                ));
            }
            let lexicon = model_dir.join("lexicon.txt");
            let rules: Vec<String> = ["date.fst", "number.fst", "phone.fst", "new_heteronym.fst"]
                .iter()
                .map(|name| model_dir.join(name))
                .filter(|path| path.exists())
                .map(|path| path.to_string_lossy().into_owned())
                .collect();
            let rules = if rules.is_empty() {
                None
            } else {
                Some(
                    std::ffi::CString::new(rules.join(","))
                        .map_err(|_| "invalid TTS rule path".to_owned())?,
                )
            };
            let to_c = |path: &Path| {
                std::ffi::CString::new(path.to_string_lossy().as_bytes())
                    .map_err(|_| "invalid TTS model path".to_owned())
            };
            let model = to_c(&model)?;
            let tokens = to_c(&tokens)?;
            let lexicon = to_c(&lexicon)?;
            let tts = unsafe {
                shim::zenny_tts_create(
                    model.as_ptr(),
                    tokens.as_ptr(),
                    lexicon.as_ptr(),
                    rules
                        .as_ref()
                        .map_or(std::ptr::null(), |rules| rules.as_ptr()),
                    4,
                )
            };
            if tts.is_null() {
                return Err("failed to initialize MeloTTS".to_owned());
            }
            Ok(Self {
                model_dir: model_dir.to_path_buf(),
                tts: OfflineTts(tts),
            })
        }
        #[cfg(not(sherpa_onnx))]
        {
            let _ = model_dir;
            Err("sherpa-onnx support is not linked in this build".to_owned())
        }
    }

    pub fn model_dir(&self) -> &Path {
        &self.model_dir
    }

    /// Generates speech for `text`, validating like the C++ service.
    pub fn synthesize_audio(&self, text: &str, speed: f32) -> Result<TtsAudio, String> {
        if text.is_empty()
            || text.len() > 10_000
            || !speed.is_finite()
            || !(0.25..=4.0).contains(&speed)
        {
            return Err("text must be nonempty and speed must be 0.25..4".to_owned());
        }
        #[cfg(sherpa_onnx)]
        {
            let text = std::ffi::CString::new(text)
                .map_err(|_| "text contains a null character".to_owned())?;
            let mut count = 0i32;
            let mut sample_rate = 0i32;
            let samples = unsafe {
                shim::zenny_tts_generate(
                    self.tts.0,
                    text.as_ptr(),
                    speed,
                    0.2,
                    &mut count,
                    &mut sample_rate,
                )
            };
            if samples.is_null() || count <= 0 || sample_rate <= 0 {
                if !samples.is_null() {
                    unsafe { shim::zenny_tts_free_audio(samples) };
                }
                return Err("MeloTTS synthesis failed".to_owned());
            }
            let slice = unsafe { std::slice::from_raw_parts(samples, count as usize) };
            let result = TtsAudio {
                samples: slice.to_vec(),
                sample_rate,
            };
            unsafe { shim::zenny_tts_free_audio(samples) };
            Ok(result)
        }
        #[cfg(not(sherpa_onnx))]
        {
            let _ = (text, speed);
            Err("sherpa-onnx support is not linked in this build".to_owned())
        }
    }

    /// Synthesizes and returns a mono 16-bit WAV.
    pub fn synthesize_wav(&self, text: &str, speed: f32) -> Result<Vec<u8>, String> {
        let audio = self.synthesize_audio(text, speed)?;
        let pcm = crate::audio::resample_float_to_pcm16(
            &audio.samples,
            audio.sample_rate,
            audio.sample_rate,
        );
        crate::audio::encode_pcm16_wav(&pcm, audio.sample_rate, 1)
    }
}

#[cfg(test)]
mod tests {
    use super::MeloTts;

    #[test]
    fn reports_a_missing_model() {
        let error = MeloTts::new(std::path::Path::new("definitely-missing"))
            .map(|_| ())
            .unwrap_err();
        assert!(
            error.starts_with("MeloTTS model not installed at")
                || error == "sherpa-onnx support is not linked in this build",
            "unexpected error: {error}"
        );
    }

    /// Live synthesis with the installed model:
    /// `cargo test -p zenny-core --features sherpa-onnx --lib synthesizes_speech -- --ignored`
    #[cfg(sherpa_onnx)]
    #[test]
    #[ignore = "needs the Melo model installed"]
    fn synthesizes_speech() {
        let model_dir = zenny_platform::app_data_dir()
            .join("models")
            .join("vits-melo-tts-zh_en");
        assert!(
            model_dir.is_dir(),
            "install the Melo model at {}",
            model_dir.display()
        );
        let tts = MeloTts::new(&model_dir).expect("model loads");
        let wav = tts.synthesize_wav("你好，世界", 1.0).expect("synthesis");
        assert_eq!(&wav[0..4], b"RIFF");
        assert!(wav.len() > 1000);
        let rate = u32::from_le_bytes(wav[24..28].try_into().unwrap());
        assert!(rate > 0);
        println!("melo wav: {} bytes at {rate} Hz", wav.len());
    }
}
