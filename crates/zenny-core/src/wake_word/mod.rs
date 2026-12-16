//! Wake word detection, ported from `src/core/wake_word_service.cpp`.
//!
//! The pure parts live here: the KWS model layout, the preset phrases and the
//! conversion of a wake phrase into the pinyin token rule the keyword spotter
//! expects. The microphone-driven service sits on top.

use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

/// The pinyin table generated for the C++ build from this text file
/// (`resources/misc/hanzi_ppinyin.txt`, one `HEX<TAB>pinyin` line per hanzi).
const HANZI_PINYIN: &str = include_str!(concat!(
    env!("CARGO_MANIFEST_DIR"),
    "/../../resources/misc/hanzi_ppinyin.txt"
));

/// Model files of a keyword-spotting (transducer) model directory.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct KwsModelFiles {
    pub encoder: PathBuf,
    pub decoder: PathBuf,
    pub joiner: PathBuf,
    pub tokens: PathBuf,
}

/// A preset wake phrase and the hand-written pinyin rule for it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct WakeWordPreset {
    pub label: &'static str,
    pub keyword_rule: &'static str,
}

/// Downloadable KWS model for a wake word language.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct WakeWordModelSpec {
    pub language: &'static str,
    pub dir_name: &'static str,
    pub url: &'static str,
}

/// The KWS model for `language` (`en` or `zh`), like `wakeWordModelSpec`.
pub fn wake_word_model_spec(language: &str) -> WakeWordModelSpec {
    if language == "en" {
        return WakeWordModelSpec {
            language: "en",
            dir_name: "sherpa-onnx-kws-zipformer-gigaspeech-3.3M-2024-01-01",
            url: "https://github.com/k2-fsa/sherpa-onnx/releases/download/kws-models/sherpa-onnx-kws-zipformer-gigaspeech-3.3M-2024-01-01.tar.bz2",
        };
    }
    WakeWordModelSpec {
        language: "zh",
        dir_name: "sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01",
        url: "https://github.com/k2-fsa/sherpa-onnx/releases/download/kws-models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01.tar.bz2",
    }
}

/// The built-in wake phrases, like `wakeWordPresets`.
pub fn wake_word_presets() -> &'static [WakeWordPreset] {
    &[
        WakeWordPreset {
            label: "开始录音",
            keyword_rule: "k āi sh ǐ l ù y īn @开始录音",
        },
        WakeWordPreset {
            label: "开始输入",
            keyword_rule: "k āi sh ǐ sh ū r ù @开始输入",
        },
        WakeWordPreset {
            label: "你好小智",
            keyword_rule: "n ǐ h ǎo x iǎo zh ì @你好小智",
        },
        WakeWordPreset {
            label: "小智小智",
            keyword_rule: "x iǎo zh ì x iǎo zh ì @小智小智",
        },
        WakeWordPreset {
            label: "语音输入",
            keyword_rule: "y ǔ y īn sh ū r ù @语音输入",
        },
        WakeWordPreset {
            label: "唤醒输入",
            keyword_rule: "h uàn x ǐng sh ū r ù @唤醒输入",
        },
    ]
}

/// Whether the model directory contains a usable KWS model.
pub fn is_wake_word_model_installed(model_dir: &Path) -> bool {
    find_kws_model_files(model_dir).is_some()
}

/// Locates `tokens.txt` and the encoder/decoder/joiner ONNX files, preferring
/// the int8 encoder/joiner and the float decoder like the C++ version.
pub fn find_kws_model_files(model_dir: &Path) -> Option<KwsModelFiles> {
    if !model_dir.is_dir() {
        return None;
    }
    let tokens = model_dir.join("tokens.txt");
    if !tokens.is_file() {
        return None;
    }
    let mut encoder: Option<PathBuf> = None;
    let mut decoder: Option<PathBuf> = None;
    let mut joiner: Option<PathBuf> = None;
    for entry in std::fs::read_dir(model_dir).ok()? {
        let entry = entry.ok()?;
        if !entry.path().is_file() {
            continue;
        }
        let name = entry.file_name().to_string_lossy().into_owned();
        if !name.ends_with(".onnx") {
            continue;
        }
        let path = entry.path();
        if name.starts_with("encoder") {
            pick_best(&mut encoder, path, true);
        } else if name.starts_with("decoder") {
            pick_best(&mut decoder, path, false);
        } else if name.starts_with("joiner") {
            pick_best(&mut joiner, path, true);
        }
    }
    Some(KwsModelFiles {
        encoder: encoder?,
        decoder: decoder?,
        joiner: joiner?,
        tokens,
    })
}

/// Keeps the candidate whose int8-ness matches the preference; the first one
/// otherwise.
fn pick_best(slot: &mut Option<PathBuf>, candidate: PathBuf, prefer_int8: bool) {
    let is_int8 = candidate
        .file_name()
        .map(|name| name.to_string_lossy().contains(".int8.onnx"))
        .unwrap_or(false);
    match slot {
        None => *slot = Some(candidate),
        Some(_) if is_int8 == prefer_int8 => *slot = Some(candidate),
        Some(_) => {}
    }
}

fn pinyin_map() -> &'static HashMap<u32, &'static str> {
    static MAP: OnceLock<HashMap<u32, &'static str>> = OnceLock::new();
    MAP.get_or_init(|| {
        let mut map = HashMap::with_capacity(22_000);
        for line in HANZI_PINYIN.lines() {
            let line = line.strip_suffix('\r').unwrap_or(line);
            let Some((hex, pinyin)) = line.split_once('\t') else {
                continue;
            };
            let Ok(codepoint) = u32::from_str_radix(hex, 16) else {
                continue;
            };
            if !pinyin.is_empty() {
                map.insert(codepoint, pinyin);
            }
        }
        map
    })
}

/// Converts a Chinese wake phrase to `"<pinyin tokens> @<phrase>"`, or None
/// when a character has no pinyin or the phrase is empty.
pub fn convert_phrase_to_kws_rule(phrase: &str) -> Option<String> {
    let pinyin = pinyin_map();
    let mut tokens = String::new();
    for character in phrase.chars() {
        if matches!(character, ' ' | '\t' | '_') {
            continue;
        }
        if character.is_ascii_alphabetic() {
            if !tokens.is_empty() {
                tokens.push(' ');
            }
            tokens.push(character.to_ascii_uppercase());
            continue;
        }
        if let Some(value) = pinyin.get(&(character as u32)) {
            if !tokens.is_empty() {
                tokens.push(' ');
            }
            tokens.push_str(value);
            continue;
        }
        return None;
    }
    if tokens.is_empty() {
        return None;
    }
    Some(format!("{tokens} @{phrase}"))
}

/// Reads the model's `tokens.txt` into the set of real tokens, skipping the
/// `<...>` special ones.
pub fn load_token_set(tokens_path: &Path) -> HashSet<String> {
    let mut tokens = HashSet::new();
    let Ok(text) = std::fs::read_to_string(tokens_path) else {
        return tokens;
    };
    for line in text.lines() {
        let line = line.strip_suffix('\r').unwrap_or(line);
        let token = line.split([' ', '\t']).next().unwrap_or(line);
        if !token.is_empty() && !token.starts_with('<') {
            tokens.insert(token.to_owned());
        }
    }
    tokens
}

/// Converts an English wake phrase to BPE tokens (each word prefixed with
/// `▁`), or None when a word cannot be split into tokens.
pub fn convert_english_phrase_to_kws_rule(
    phrase: &str,
    token_set: &HashSet<String>,
) -> Option<String> {
    let mut pieces: Vec<String> = Vec::new();
    for word in phrase.split([' ', '\t', '_']).filter(|word| !word.is_empty()) {
        let mut encoded = String::from("▁");
        for character in word.chars() {
            if character.is_ascii_lowercase() {
                encoded.push(character.to_ascii_uppercase());
            } else if character.is_ascii_uppercase() || character == '\'' {
                encoded.push(character);
            } else {
                return None;
            }
        }
        let mut position = 0;
        while position < encoded.len() {
            let mut matched = 0;
            for length in (1..=encoded.len() - position).rev() {
                let Some(candidate) = encoded.get(position..position + length) else {
                    continue;
                };
                if token_set.contains(candidate) {
                    matched = length;
                    pieces.push(candidate.to_owned());
                    break;
                }
            }
            if matched == 0 {
                return None;
            }
            position += matched;
        }
    }
    if pieces.is_empty() {
        return None;
    }
    Some(format!("{} @{phrase}", pieces.join(" ")))
}

/// Builds the newline-separated keyword rules for the spotter from the
/// configured wake phrases (`\n`, `,`, `，`, `、`, `;` and `；` separate them).
pub fn build_keywords_buffer(raw: &str, language: &str, tokens_path: &Path) -> String {    const SEPARATORS: [&str; 6] = ["\n", ",", "，", "、", ";", "；"];
    let is_english = language == "en";
    let token_set = if is_english {
        load_token_set(tokens_path)
    } else {
        HashSet::new()
    };
    let mut buffer = String::new();
    let mut append_line = |line: &str| {
        if !buffer.is_empty() {
            buffer.push('\n');
        }
        buffer.push_str(line);
    };
    for part in raw.split(|character: char| SEPARATORS.iter().any(|sep| sep.contains(character)))
    {
        let token = part.trim_matches([' ', '\t', '\r', '　']);
        if token.is_empty() {
            continue;
        }
        if token.contains('@') {
            append_line(token);
        } else if is_english {
            if let Some(converted) = convert_english_phrase_to_kws_rule(token, &token_set) {
                append_line(&converted);
            }
        } else if let Some(preset) = wake_word_presets()
            .iter()
            .find(|preset| preset.label == token)
        {
            append_line(preset.keyword_rule);
        } else if let Some(converted) = convert_phrase_to_kws_rule(token) {
            append_line(&converted);
        }
    }
    if buffer.is_empty() {
        if is_english
            && let Some(fallback) = convert_english_phrase_to_kws_rule("START RECORDING", &token_set)
        {
            buffer = fallback;
        }
        if buffer.is_empty() {
            buffer = wake_word_presets()[0].keyword_rule.to_owned();
        }
    }
    buffer
}

#[cfg(sherpa_onnx)]
mod shim {
    use std::ffi::{c_char, c_float, c_int, c_void};

    unsafe extern "C" {
        pub fn zenny_keyword_spotter_create(
            encoder: *const c_char,
            decoder: *const c_char,
            joiner: *const c_char,
            tokens: *const c_char,
            keywords: *const c_char,
            threads: c_int,
        ) -> *mut c_void;
        pub fn zenny_keyword_spotter_destroy(spotter: *mut c_void);
        pub fn zenny_keyword_stream_create(spotter: *mut c_void) -> *mut c_void;
        pub fn zenny_keyword_stream_destroy(stream: *mut c_void);
        pub fn zenny_keyword_stream_accept(
            stream: *mut c_void,
            samples: *const c_float,
            count: c_int,
            sample_rate: c_int,
        );
        pub fn zenny_keyword_stream_ready(spotter: *mut c_void, stream: *mut c_void) -> c_int;
        pub fn zenny_keyword_stream_decode(spotter: *mut c_void, stream: *mut c_void);
        pub fn zenny_keyword_result(spotter: *mut c_void, stream: *mut c_void) -> *mut c_char;
        pub fn zenny_keyword_stream_reset(spotter: *mut c_void, stream: *mut c_void);
        pub fn zenny_free_text(text: *mut c_char);
    }
}

/// A loaded keyword spotter and its stream, mirroring the C++
/// `SherpaOnnxKeywordSpotter` pair.
pub struct KeywordSpotter {
    #[cfg(sherpa_onnx)]
    spotter: *mut std::ffi::c_void,
    #[cfg(sherpa_onnx)]
    stream: *mut std::ffi::c_void,
}

// Used behind a Mutex/worker thread, like the recognizer.
#[cfg(sherpa_onnx)]
unsafe impl Send for KeywordSpotter {}

#[cfg(sherpa_onnx)]
impl Drop for KeywordSpotter {
    fn drop(&mut self) {
        unsafe {
            if !self.stream.is_null() {
                shim::zenny_keyword_stream_destroy(self.stream);
            }
            if !self.spotter.is_null() {
                shim::zenny_keyword_spotter_destroy(self.spotter);
            }
        }
    }
}

impl KeywordSpotter {
    /// Loads the KWS model and creates its stream.
    pub fn new(files: &KwsModelFiles, keywords: &str) -> Result<Self, String> {
        #[cfg(sherpa_onnx)]
        {
            let path = |path: &Path, label: &str| {
                std::ffi::CString::new(path.to_string_lossy().as_bytes())
                    .map_err(|_| format!("invalid {label} path"))
            };
            let encoder = path(&files.encoder, "encoder")?;
            let decoder = path(&files.decoder, "decoder")?;
            let joiner = path(&files.joiner, "joiner")?;
            let tokens = path(&files.tokens, "tokens")?;
            let keywords = std::ffi::CString::new(keywords)
                .map_err(|_| "invalid keyword rule".to_owned())?;
            let spotter = unsafe {
                shim::zenny_keyword_spotter_create(
                    encoder.as_ptr(),
                    decoder.as_ptr(),
                    joiner.as_ptr(),
                    tokens.as_ptr(),
                    keywords.as_ptr(),
                    1,
                )
            };
            if spotter.is_null() {
                return Err("failed to initialize keyword spotter".to_owned());
            }
            let stream = unsafe { shim::zenny_keyword_stream_create(spotter) };
            if stream.is_null() {
                unsafe { shim::zenny_keyword_spotter_destroy(spotter) };
                return Err("failed to create keyword stream".to_owned());
            }
            Ok(Self { spotter, stream })
        }
        #[cfg(not(sherpa_onnx))]
        {
            let _ = (files, keywords);
            Err("sherpa-onnx support is not linked in this build".to_owned())
        }
    }

    /// Feeds mono float samples at `rate` hertz to the stream.
    pub fn accept(&mut self, samples: &[f32], rate: i32) {
        #[cfg(sherpa_onnx)]
        if !samples.is_empty() {
            unsafe {
                shim::zenny_keyword_stream_accept(
                    self.stream,
                    samples.as_ptr(),
                    samples.len() as i32,
                    rate,
                );
            }
        }
        #[cfg(not(sherpa_onnx))]
        let _ = (samples, rate);
    }

    /// Decodes everything that is ready and returns the first detected
    /// keyword, resetting the stream afterwards. Call it after each `accept`.
    pub fn detected(&mut self) -> Option<String> {
        #[cfg(sherpa_onnx)]
        unsafe {
            while shim::zenny_keyword_stream_ready(self.spotter, self.stream) != 0 {
                shim::zenny_keyword_stream_decode(self.spotter, self.stream);
                let text = shim::zenny_keyword_result(self.spotter, self.stream);
                if text.is_null() {
                    continue;
                }
                let keyword = std::ffi::CStr::from_ptr(text)
                    .to_string_lossy()
                    .into_owned();
                shim::zenny_free_text(text);
                if keyword.is_empty() {
                    continue;
                }
                shim::zenny_keyword_stream_reset(self.spotter, self.stream);
                return Some(keyword);
            }
            None
        }
        #[cfg(not(sherpa_onnx))]
        None
    }
}

/// What the wake word listener needs from the configuration.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct WakeWordConfig {
    pub model_dir: PathBuf,
    pub wake_word: String,
    pub language: String,
}

/// Reads `settings.wakeWord*`, returning None when listening is disabled.
/// Mirrors the `refreshWakeWord` lambda of `service_runtime.cpp`: language
/// defaults to `zh`, the phrase to 开始录音 and the model directory to the
/// language's standard KWS model.
pub fn wake_word_config(
    document: &serde_json::Value,
    options: &crate::service::ServiceOptions,
) -> Option<WakeWordConfig> {
    let settings = document.get("settings")?;
    if !settings
        .get("wakeWordEnabled")
        .and_then(serde_json::Value::as_bool)
        .unwrap_or(false)
    {
        return None;
    }
    let language = settings
        .get("wakeWordLanguage")
        .and_then(serde_json::Value::as_str)
        .unwrap_or("zh")
        .to_owned();
    let wake_word = settings
        .get("wakeWord")
        .and_then(serde_json::Value::as_str)
        .unwrap_or("开始录音")
        .to_owned();
    let dir_name = settings
        .get("wakeWordModelDirName")
        .and_then(serde_json::Value::as_str)
        .unwrap_or_else(|| wake_word_model_spec(&language).dir_name);
    Some(WakeWordConfig {
        model_dir: crate::service::resolve_model_dir(options, dir_name),
        wake_word,
        language,
    })
}

/// Listens on the microphone and reports detected wake phrases, like the C++
/// `WakeWordService`. Dropping it stops the listener.
pub struct WakeWordService {
    stop: std::sync::Arc<std::sync::atomic::AtomicBool>,
    worker: Option<std::thread::JoinHandle<()>>,
}

impl WakeWordService {
    /// Opens the model and the microphone, then starts the detection thread.
    /// The callback runs on that thread.
    pub fn start(
        config: &WakeWordConfig,
        on_detected: impl Fn(String) + Send + 'static,
    ) -> Result<Self, String> {
        Self::start_gated(config, on_detected, || false)
    }

    /// Like `start`, but skips samples while `paused` returns true (the
    /// service pauses detection while a recording is in progress).
    pub(crate) fn start_gated(
        config: &WakeWordConfig,
        on_detected: impl Fn(String) + Send + 'static,
        paused: impl Fn() -> bool + Send + 'static,
    ) -> Result<Self, String> {
        let files = find_kws_model_files(&config.model_dir)
            .ok_or_else(|| "wake word model is not installed".to_owned())?;
        let keywords =
            build_keywords_buffer(&config.wake_word, &config.language, &files.tokens);
        let mut spotter = KeywordSpotter::new(&files, &keywords)?;
        let stop = std::sync::Arc::new(std::sync::atomic::AtomicBool::new(false));
        let thread_stop = std::sync::Arc::clone(&stop);
        let (ready_tx, ready_rx) = std::sync::mpsc::channel();
        let worker = std::thread::spawn(move || {
            let mut recorder = match crate::audio::Recorder::start(None) {
                Ok(recorder) => {
                    let _ = ready_tx.send(Ok(()));
                    recorder
                }
                Err(error) => {
                    let _ = ready_tx.send(Err(error));
                    return;
                }
            };
            let rate = recorder.format().sample_rate as i32;
            while !thread_stop.load(std::sync::atomic::Ordering::Relaxed) {
                let samples = recorder.drain();
                if paused() {
                    continue;
                }
                if samples.is_empty() {
                    std::thread::sleep(std::time::Duration::from_millis(10));
                    continue;
                }
                let floats: Vec<f32> = samples
                    .iter()
                    .map(|sample| f32::from(*sample) / 32_768.0)
                    .collect();
                spotter.accept(&floats, rate);
                if let Some(keyword) = spotter.detected() {
                    on_detected(keyword);
                }
            }
        });
        ready_rx
            .recv()
            .map_err(|_| "wake word capture thread failed".to_owned())??;
        Ok(Self {
            stop,
            worker: Some(worker),
        })
    }

    pub fn running(&self) -> bool {
        self.worker.is_some()
    }

    /// Stops the listener and waits for the thread.
    pub fn stop(&mut self) {
        self.stop
            .store(true, std::sync::atomic::Ordering::Relaxed);
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

impl Drop for WakeWordService {
    fn drop(&mut self) {
        self.stop();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wake_word_config_uses_the_documented_defaults_and_overrides() {
        let options = crate::service::ServiceOptions {
            root: PathBuf::from("root"),
            ..Default::default()
        };
        assert_eq!(
            wake_word_config(
                &serde_json::json!({"settings": {"wakeWordEnabled": false}}),
                &options
            ),
            None
        );
        assert_eq!(wake_word_config(&serde_json::json!({}), &options), None);

        let defaults = serde_json::json!({"settings": {"wakeWordEnabled": true}});
        let config = wake_word_config(&defaults, &options).unwrap();
        assert_eq!(config.wake_word, "开始录音");
        assert_eq!(config.language, "zh");
        assert!(
            config
                .model_dir
                .ends_with("sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01")
        );

        let custom = serde_json::json!({"settings": {
            "wakeWordEnabled": true,
            "wakeWordLanguage": "en",
            "wakeWord": "hello world",
            "wakeWordModelDirName": "custom-kws"
        }});
        let config = wake_word_config(&custom, &options).unwrap();
        assert_eq!(config.wake_word, "hello world");
        assert_eq!(config.language, "en");
        assert!(config.model_dir.ends_with("custom-kws"));
    }

    #[test]
    fn starting_without_the_model_reports_it() {
        let config = WakeWordConfig {
            model_dir: PathBuf::from("does-not-exist"),
            wake_word: "开始录音".to_owned(),
            language: "zh".to_owned(),
        };
        let error = WakeWordService::start(&config, |_| {})
            .err()
            .expect("start fails");
        assert!(error.contains("not installed"), "{error}");
    }

    #[test]
    fn model_specs_follow_the_language() {
        let zh = wake_word_model_spec("zh");
        assert_eq!(zh.dir_name, "sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01");
        assert!(zh.url.ends_with("wenetspeech-3.3M-2024-01-01.tar.bz2"));
        let en = wake_word_model_spec("en");
        assert_eq!(en.dir_name, "sherpa-onnx-kws-zipformer-gigaspeech-3.3M-2024-01-01");
        assert!(en.url.contains("gigaspeech"));
    }

    #[test]
    fn presets_are_consistent_with_the_pinyin_table() {
        for preset in wake_word_presets() {
            assert_eq!(
                convert_phrase_to_kws_rule(preset.label).as_deref(),
                Some(preset.keyword_rule),
                "{}",
                preset.label
            );
        }
    }

    #[test]
    fn converts_phrases_outside_the_presets() {
        let rule = convert_phrase_to_kws_rule("你好世界").unwrap();
        assert!(rule.starts_with("n ǐ h ǎo"), "{rule}");
        assert!(rule.ends_with("@你好世界"), "{rule}");
        assert_eq!(convert_phrase_to_kws_rule("🙂"), None);
        assert_eq!(convert_phrase_to_kws_rule("   "), None);
    }

    #[test]
    fn english_words_are_split_into_model_tokens() {
        let tokens: HashSet<String> = ["▁HELLO", "▁WOR", "LD"]
            .into_iter()
            .map(str::to_owned)
            .collect();
        assert_eq!(
            convert_english_phrase_to_kws_rule("hello world", &tokens).as_deref(),
            Some("▁HELLO ▁WOR LD @hello world")
        );
        assert_eq!(convert_english_phrase_to_kws_rule("hi", &tokens), None);
    }

    #[test]
    fn builds_one_rule_per_separated_phrase() {
        let dir = tempfile::tempdir().unwrap();
        let tokens = dir.path().join("tokens.txt");
        std::fs::write(&tokens, "▁HELLO 1\n▁WORLD 2\n<blk> 0\n").unwrap();
        let buffer = build_keywords_buffer("开始录音，你好小智; 自定义", "zh", &tokens);
        let lines: Vec<&str> = buffer.lines().collect();
        assert_eq!(lines.len(), 3);
        assert_eq!(lines[0], wake_word_presets()[0].keyword_rule);
        assert_eq!(lines[1], wake_word_presets()[2].keyword_rule);
        assert!(lines[2].ends_with("@自定义"));

        let english = build_keywords_buffer("hello world", "en", &tokens);
        assert_eq!(english, "▁HELLO ▁WORLD @hello world");

        let fallback = build_keywords_buffer("", "zh", &tokens);
        assert_eq!(fallback, wake_word_presets()[0].keyword_rule);
    }

    #[test]
    fn finds_the_kws_model_files_and_prefers_int8() {
        let dir = tempfile::tempdir().unwrap();
        assert!(!is_wake_word_model_installed(dir.path()));
        std::fs::write(dir.path().join("tokens.txt"), "<blk> 0\n").unwrap();
        for name in [
            "encoder-epoch-12-avg-2.onnx",
            "encoder-epoch-12-avg-2.int8.onnx",
            "decoder-epoch-12-avg-2.onnx",
            "decoder-epoch-12-avg-2.int8.onnx",
            "joiner-epoch-12-avg-2.onnx",
            "joiner-epoch-12-avg-2.int8.onnx",
        ] {
            std::fs::write(dir.path().join(name), b"x").unwrap();
        }
        let files = find_kws_model_files(dir.path()).unwrap();
        assert_eq!(files.encoder.file_name().unwrap(), "encoder-epoch-12-avg-2.int8.onnx");
        assert_eq!(files.decoder.file_name().unwrap(), "decoder-epoch-12-avg-2.onnx");
        assert_eq!(files.joiner.file_name().unwrap(), "joiner-epoch-12-avg-2.int8.onnx");
        assert_eq!(files.tokens, dir.path().join("tokens.txt"));
        assert!(is_wake_word_model_installed(dir.path()));
    }

    /// Needs the downloaded KWS model and sherpa-onnx linked
    /// (`SHERPA_ONNX_LIB_DIR`); run with `--ignored`.
    #[test]
    #[ignore = "needs the KWS model and sherpa-onnx linked"]
    fn detects_a_wake_word_with_the_real_model() {
        let spec = wake_word_model_spec("zh");
        let model_dir = zenny_platform::app_data_dir()
            .join("models")
            .join(spec.dir_name);
        let files = find_kws_model_files(&model_dir).expect("KWS model installed");
        // test_wavs/3.wav says "文森特卡索是全球知名的法国性格派演员。" and no
        // wake phrase is in the other clips, so this pairing is the one that
        // must trigger.
        let phrase = "文森特卡索";
        let keywords = build_keywords_buffer(phrase, "zh", &files.tokens);
        let wav = std::fs::read(model_dir.join("test_wavs").join("3.wav")).unwrap();
        let (samples, rate) = crate::asr::decode_recognition_audio(&wav).unwrap();
        let floats: Vec<f32> = samples
            .iter()
            .map(|sample| f32::from(*sample) / 32_768.0)
            .collect();
        let mut spotter = KeywordSpotter::new(&files, &keywords).expect("spotter loads");
        let mut detected = None;
        for chunk in floats.chunks(1600) {
            spotter.accept(chunk, rate);
            if let Some(keyword) = spotter.detected() {
                detected = Some(keyword);
                break;
            }
        }
        eprintln!("keywords: {keywords:?}, detected: {detected:?}");
        assert!(detected.is_some(), "no keyword detected for {phrase}");
    }
}
