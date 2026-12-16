//! C ABI bridge to the sherpa-onnx recognizer.
//!
//! The Tauri desktop shell cannot link the sherpa-onnx static libraries into
//! its executable (Tauri's static VCRuntime clashes with their dynamic C++
//! runtime), so this crate builds them into a separate DLL that the shell
//! loads at runtime. Every exported function is plain C: opaque handles and
//! NUL-terminated UTF-8 strings that the caller frees.

use std::ffi::{CStr, CString, c_char, c_int, c_void};
use std::path::PathBuf;

use zenny_core::asr::{AsrConfig, AsrService};
use zenny_core::wake_word::{KeywordSpotter, KwsModelFiles};

/// Returns 1: loading this library is what enables sherpa-onnx support.
#[unsafe(no_mangle)]
pub extern "C" fn zenny_sherpa_linked() -> c_int {
    1
}

/// Builds a recognizer from the individual configuration fields.
///
/// Returns null on failure; `zenny_sherpa_last_error` then holds the message.
///
/// # Safety
/// Every string pointer must be null or a valid NUL-terminated string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn zenny_sherpa_create(
    model_dir: *const c_char,
    sense_voice_model: *const c_char,
    tokens: *const c_char,
    language: *const c_char,
    use_itn: c_int,
    sample_rate: c_int,
    feature_dim: c_int,
    num_threads: c_int,
) -> *mut c_void {
    let config = AsrConfig {
        model_dir: PathBuf::from(string(model_dir)),
        sense_voice_model: string(sense_voice_model),
        tokens: string(tokens),
        language: string(language),
        use_itn: use_itn != 0,
        sample_rate,
        feature_dim,
        num_threads,
    };
    match AsrService::new(config) {
        Ok(service) => Box::into_raw(Box::new(service)).cast(),
        Err(error) => {
            set_last_error(error);
            std::ptr::null_mut()
        }
    }
}

/// Transcribes mono 16-bit PCM. Returns null on failure (see
/// `zenny_sherpa_last_error`) or an empty string when nothing was recognized;
/// the caller frees a non-null result with `zenny_sherpa_free_text`.
///
/// # Safety
/// `handle` must come from `zenny_sherpa_create`; `samples` must point to
/// `len` readable `i16` values.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn zenny_sherpa_transcribe(
    handle: *mut c_void,
    samples: *const i16,
    len: usize,
    rate: c_int,
) -> *mut c_char {
    if handle.is_null() || (samples.is_null() && len > 0) {
        set_last_error("invalid recognizer handle or samples".to_owned());
        return std::ptr::null_mut();
    }
    let service = unsafe { &*handle.cast::<AsrService>() };
    let samples = if len == 0 {
        &[][..]
    } else {
        unsafe { std::slice::from_raw_parts(samples, len) }
    };
    match service.transcribe_pcm(samples, rate) {
        Ok(text) => CString::new(text)
            .map(CString::into_raw)
            .unwrap_or(std::ptr::null_mut()),
        Err(error) => {
            set_last_error(error);
            std::ptr::null_mut()
        }
    }
}

/// Frees a string returned by `zenny_sherpa_transcribe`.
///
/// # Safety
/// `text` must be null or a pointer returned by `zenny_sherpa_transcribe`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn zenny_sherpa_free_text(text: *mut c_char) {
    if !text.is_null() {
        drop(unsafe { CString::from_raw(text) });
    }
}

/// Frees a recognizer returned by `zenny_sherpa_create`.
///
/// # Safety
/// `handle` must be null or a pointer returned by `zenny_sherpa_create`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn zenny_sherpa_destroy(handle: *mut c_void) {
    if !handle.is_null() {
        drop(unsafe { Box::from_raw(handle.cast::<AsrService>()) });
    }
}

/// Returns the last error message, or an empty string. Valid until the next
/// call on the same thread; copy it if it is needed longer.
#[unsafe(no_mangle)]
pub extern "C" fn zenny_sherpa_last_error() -> *const c_char {
    LAST_ERROR.with(|error| error.borrow().as_ptr())
}

thread_local! {
    static LAST_ERROR: std::cell::RefCell<CString> =
        std::cell::RefCell::new(CString::default());
}

/// Creates a keyword spotter for a transducer KWS model. `keywords` is the
/// newline-separated rule buffer from `zenny_core::wake_word`. Returns null on
/// failure (see `zenny_sherpa_last_error`).
///
/// # Safety
/// Every string pointer must be null or a valid NUL-terminated string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn zenny_sherpa_kws_create(
    encoder: *const c_char,
    decoder: *const c_char,
    joiner: *const c_char,
    tokens: *const c_char,
    keywords: *const c_char,
    threads: c_int,
) -> *mut c_void {
    let _ = threads;
    let files = KwsModelFiles {
        encoder: PathBuf::from(string(encoder)),
        decoder: PathBuf::from(string(decoder)),
        joiner: PathBuf::from(string(joiner)),
        tokens: PathBuf::from(string(tokens)),
    };
    match KeywordSpotter::new(&files, &string(keywords)) {
        Ok(spotter) => Box::into_raw(Box::new(spotter)).cast(),
        Err(error) => {
            set_last_error(error);
            std::ptr::null_mut()
        }
    }
}

/// Feeds mono float samples to a keyword spotter.
///
/// # Safety
/// `handle` must come from `zenny_sherpa_kws_create` and `samples` must point
/// to `len` readable `f32` values.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn zenny_sherpa_kws_accept(
    handle: *mut c_void,
    samples: *const f32,
    len: usize,
    rate: c_int,
) {
    if handle.is_null() || (samples.is_null() && len > 0) {
        return;
    }
    let spotter = unsafe { &mut *handle.cast::<KeywordSpotter>() };
    let samples = if len == 0 {
        &[][..]
    } else {
        unsafe { std::slice::from_raw_parts(samples, len) }
    };
    spotter.accept(samples, rate);
}

/// Returns a detected keyword (free with `zenny_sherpa_free_text`) or null.
///
/// # Safety
/// `handle` must come from `zenny_sherpa_kws_create`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn zenny_sherpa_kws_detected(handle: *mut c_void) -> *mut c_char {
    if handle.is_null() {
        return std::ptr::null_mut();
    }
    let spotter = unsafe { &mut *handle.cast::<KeywordSpotter>() };
    match spotter.detected() {
        Some(text) => CString::new(text)
            .map(CString::into_raw)
            .unwrap_or(std::ptr::null_mut()),
        None => std::ptr::null_mut(),
    }
}

/// Frees a keyword spotter.
///
/// # Safety
/// `handle` must be null or a pointer from `zenny_sherpa_kws_create`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn zenny_sherpa_kws_destroy(handle: *mut c_void) {
    if !handle.is_null() {
        drop(unsafe { Box::from_raw(handle.cast::<KeywordSpotter>()) });
    }
}

fn string(value: *const c_char) -> String {    if value.is_null() {
        String::new()
    } else {
        unsafe { CStr::from_ptr(value) }
            .to_string_lossy()
            .into_owned()
    }
}

fn set_last_error(message: String) {
    LAST_ERROR.with(|error| {
        *error.borrow_mut() = CString::new(message.replace('\0', " ")).unwrap_or_default();
    });
}
