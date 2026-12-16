//! Runtime loading of the sherpa-onnx bridge DLL.
//!
//! Tauri's static VCRuntime cannot share an image with the prebuilt
//! sherpa-onnx libraries, so `crates/zenny-sherpa` builds them into
//! `zenny_sherpa.dll` and this module loads it on demand. Without the DLL the
//! desktop app keeps working; only ASR reports that support is not linked.

use std::ffi::{CStr, CString, c_char, c_int, c_void};
use std::path::PathBuf;

use zenny_core::asr::AsrConfig;

/// File name of the bridge DLL.
const DLL_NAME: &str = "zenny_sherpa.dll";

type Linked = unsafe extern "C" fn() -> c_int;
type Create = unsafe extern "C" fn(
    *const c_char,
    *const c_char,
    *const c_char,
    *const c_char,
    c_int,
    c_int,
    c_int,
    c_int,
) -> *mut c_void;
type Transcribe = unsafe extern "C" fn(*mut c_void, *const i16, usize, c_int) -> *mut c_char;
type FreeText = unsafe extern "C" fn(*mut c_char);
type Destroy = unsafe extern "C" fn(*mut c_void);
type LastError = unsafe extern "C" fn() -> *const c_char;

/// Loaded bridge with its exported functions.
pub struct Sherpa {
    create: Create,
    transcribe: Transcribe,
    free_text: FreeText,
    destroy: Destroy,
    last_error: LastError,
    // Declared last so the function pointers above stay valid: fields drop in
    // declaration order, so the library is unloaded after them.
    _library: libloading::Library,
}

impl Sherpa {
    /// Loads the DLL from the first existing candidate path, if any.
    pub fn load() -> Option<Self> {
        let path = dll_path()?;
        // Safety: the file at `path` is our bridge, built from
        // crates/zenny-sherpa, and implements the C ABI used below.
        unsafe {
            let library = match libloading::Library::new(&path) {
                Ok(library) => library,
                Err(error) => {
                    eprintln!("cannot load {}: {error}", path.display());
                    return None;
                }
            };
            let linked = *library
                .get::<Linked>(b"zenny_sherpa_linked\0")
                .ok()?;
            if linked() != 1 {
                return None;
            }
            Some(Self {
                create: *library.get::<Create>(b"zenny_sherpa_create\0").ok()?,
                transcribe: *library
                    .get::<Transcribe>(b"zenny_sherpa_transcribe\0")
                    .ok()?,
                free_text: *library
                    .get::<FreeText>(b"zenny_sherpa_free_text\0")
                    .ok()?,
                destroy: *library
                    .get::<Destroy>(b"zenny_sherpa_destroy\0")
                    .ok()?,
                last_error: *library
                    .get::<LastError>(b"zenny_sherpa_last_error\0")
                    .ok()?,
                _library: library,
            })
        }
    }

    /// Transcribes mono 16-bit PCM with the configured SenseVoice model.
    pub fn transcribe_pcm(
        &self,
        config: &AsrConfig,
        samples: &[i16],
        rate: i32,
    ) -> Result<String, String> {
        let field = |value: &str| CString::new(value).map_err(|error| error.to_string());
        let model_dir = config.model_dir.to_string_lossy().into_owned();
        let model_dir = field(&model_dir)?;
        let model = field(&config.sense_voice_model)?;
        let tokens = field(&config.tokens)?;
        let language = field(&config.language)?;
        let handle = unsafe {
            (self.create)(
                model_dir.as_ptr(),
                model.as_ptr(),
                tokens.as_ptr(),
                language.as_ptr(),
                config.use_itn as c_int,
                config.sample_rate,
                config.feature_dim,
                config.num_threads,
            )
        };
        if handle.is_null() {
            return Err(self.take_error());
        }
        let text = unsafe { (self.transcribe)(handle, samples.as_ptr(), samples.len(), rate) };
        unsafe { (self.destroy)(handle) };
        if text.is_null() {
            return Err(self.take_error());
        }
        let result = unsafe { CStr::from_ptr(text) }
            .to_string_lossy()
            .into_owned();
        unsafe { (self.free_text)(text) };
        Ok(result)
    }

    fn take_error(&self) -> String {
        let pointer = unsafe { (self.last_error)() };
        if pointer.is_null() {
            return "sherpa-onnx failed".to_owned();
        }
        let message = unsafe { CStr::from_ptr(pointer) }
            .to_string_lossy()
            .into_owned();
        if message.is_empty() {
            "sherpa-onnx failed".to_owned()
        } else {
            message
        }
    }
}

/// Candidate locations for the bridge DLL, most specific first.
fn candidate_paths() -> Vec<PathBuf> {
    candidate_paths_from(
        std::env::var_os("ZENNY_SHERPA_DLL").as_deref(),
        std::env::current_exe()
            .ok()
            .and_then(|executable| executable.parent().map(PathBuf::from)),
        std::env::current_dir().ok(),
    )
}

/// The search order: an explicit `ZENNY_SHERPA_DLL`, next to the executable,
/// in its `resources` directory (where Tauri bundles resources), in the
/// executable's ancestors (test binaries live deep inside `target`), then the
/// current directory and `target/debug`.
fn candidate_paths_from(
    from_env: Option<&std::ffi::OsStr>,
    exe_dir: Option<PathBuf>,
    current_dir: Option<PathBuf>,
) -> Vec<PathBuf> {
    let mut paths = Vec::new();
    if let Some(from_env) = from_env {
        paths.push(PathBuf::from(from_env));
    }
    if let Some(directory) = exe_dir {
        paths.push(directory.join(DLL_NAME));
        paths.push(directory.join("resources").join(DLL_NAME));
        let mut ancestor = directory.parent();
        for _ in 0..6 {
            let Some(current) = ancestor else { break };
            paths.push(current.join(DLL_NAME));
            paths.push(current.join("resources").join(DLL_NAME));
            ancestor = current.parent();
        }
    }
    if let Some(directory) = current_dir {
        paths.push(directory.join(DLL_NAME));
        paths.push(directory.join("target").join("debug").join(DLL_NAME));
    }
    paths
}

/// The first candidate path that exists.
pub fn dll_path() -> Option<PathBuf> {
    candidate_paths().into_iter().find(|path| path.is_file())
}

/// Whether the bridge DLL can be found, without loading it.
pub fn available() -> bool {
    dll_path().is_some()
}

#[cfg(test)]
mod tests {
    use std::path::PathBuf;

    use super::{DLL_NAME, candidate_paths_from};

    #[test]
    fn searches_the_packaged_layout() {
        let paths = candidate_paths_from(None, Some(PathBuf::from("C:/app")), None);
        assert_eq!(paths[0], PathBuf::from("C:/app").join(DLL_NAME));
        assert_eq!(
            paths[1],
            PathBuf::from("C:/app").join("resources").join(DLL_NAME)
        );
        assert!(paths.contains(&PathBuf::from("C:/").join(DLL_NAME)));
    }

    #[test]
    fn prefers_an_explicit_dll() {
        let paths = candidate_paths_from(
            Some(std::ffi::OsStr::new("D:/dll/zenny_sherpa.dll")),
            Some(PathBuf::from("C:/app")),
            Some(PathBuf::from("C:/work")),
        );
        assert_eq!(paths[0], PathBuf::from("D:/dll/zenny_sherpa.dll"));
        assert!(paths.contains(&PathBuf::from("C:/work").join("target/debug").join(DLL_NAME)));
    }
}
