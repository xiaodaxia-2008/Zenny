//! Headless HTTP service, ported from `src/core/service_runtime.cpp`.
//!
//! The C++ service is one large Beast request handler. Here the routes live in
//! [`router`], the recognition history in [`history`], and this module owns the
//! startup path shared by the CLI and, later, the desktop shell:
//! configuration resolution, history database, listener and shutdown.

pub mod asr_cache;
pub mod history;
pub mod ocr;
pub mod overlay;
pub mod recording;
mod router;
pub mod streaming;
pub mod tts;

use std::net::IpAddr;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

use serde_json::Value;
use zenny_platform::app_data_dir;

use crate::config::{ConfigStore, DEFAULT_CONFIG_JSON};
use asr_cache::AsrCache;
use history::RecognitionHistory;
use overlay::OverlayHandle;
use recording::RecordingState;
use router::{ServiceState, build_router};
use streaming::StreamingCache;

/// Startup options, mirroring the C++ `ServiceOptions` subset that does not
/// need audio, hotkey or overlay hosts.
#[derive(Debug, Clone)]
pub struct ServiceOptions {
    pub root: PathBuf,
    pub models_dir: Option<PathBuf>,
    /// Used when a model is absent from `models_dir` (host-downloaded models).
    pub fallback_models_dir: Option<PathBuf>,
    pub config_file: Option<PathBuf>,
    pub history_file: Option<PathBuf>,
    pub listen_address: String,
    /// Origin allowed to call the API from a browser, e.g. `http://localhost:5173`.
    pub allowed_origin: Option<String>,
    pub port: u16,
    pub print_state: bool,
    pub validate_only: bool,
    pub no_hotkey: bool,
    pub version: String,
}

impl Default for ServiceOptions {
    fn default() -> Self {
        Self {
            root: std::env::current_dir().unwrap_or_else(|_| PathBuf::from(".")),
            models_dir: None,
            fallback_models_dir: None,
            config_file: None,
            history_file: None,
            listen_address: "127.0.0.1".to_owned(),
            allowed_origin: None,
            port: 8767,
            print_state: false,
            validate_only: false,
            no_hotkey: false,
            version: env!("CARGO_PKG_VERSION").to_owned(),
        }
    }
}

/// Runs the service on a fresh Tokio runtime (for the CLI and native hosts).
pub fn run_service(options: ServiceOptions) -> Result<(), String> {
    let runtime = tokio::runtime::Runtime::new().map_err(|error| error.to_string())?;
    runtime.block_on(serve(options))
}

/// The async service entry point: load, print/validate, or listen until Ctrl-C.
pub async fn serve(options: ServiceOptions) -> Result<(), String> {
    serve_until(options, shutdown_signal()).await
}

/// Serves until `shutdown` completes, then stops accepting requests.
pub async fn serve_until(
    options: ServiceOptions,
    shutdown: impl std::future::Future<Output = ()> + Send + 'static,
) -> Result<(), String> {
    let config_path = resolve_config_path(&options);
    let store = Arc::new(open_store(&options, &config_path)?);
    if options.print_state {
        let state =
            serde_json::to_string_pretty(&store.state()).map_err(|error| error.to_string())?;
        println!("{state}");
        return Ok(());
    }
    if options.validate_only {
        println!("configuration is valid");
        return Ok(());
    }

    let address: IpAddr = options
        .listen_address
        .parse()
        .map_err(|_| format!("invalid listen address: {}", options.listen_address))?;
    if !address.is_loopback() {
        return Err("service listen address must be loopback".to_owned());
    }
    let history_path = options.history_file.clone().unwrap_or_else(|| {
        config_path
            .parent()
            .unwrap_or_else(|| Path::new("."))
            .join("history.db")
    });
    let history = RecognitionHistory::open(&history_path)
        .map_err(|error| format!("Cannot open history: {error}"))?;
    let listener = tokio::net::TcpListener::bind((address, options.port))
        .await
        .map_err(|error| error.to_string())?;
    let port = listener
        .local_addr()
        .map_err(|error| error.to_string())?
        .port();
    let overlay = if options.no_hotkey {
        OverlayHandle::disabled()
    } else {
        match zenny_platform::overlay::VoiceOverlay::new() {
            Ok(overlay) => OverlayHandle::new(Arc::new(overlay)),
            Err(error) => {
                eprintln!("[zenny] overlay unavailable: {error}");
                OverlayHandle::disabled()
            }
        }
    };
    let state = ServiceState::new(
        store,
        Arc::new(Mutex::new(history)),
        Arc::new(AsrCache::default()),
        Arc::new(RecordingState::default()),
        Arc::new(StreamingCache::default()),
        Arc::new(tts::TtsCache::default()),
        Arc::new(Mutex::new(None)),
        Arc::new(ocr::OcrCache::default()),
        overlay,
        Arc::new(options),
        port,
    );
    let _hotkey = if state.options.no_hotkey {
        None
    } else {
        spawn_hotkey_worker(state.clone())
    };
    let _revision_hotkey = if state.options.no_hotkey {
        None
    } else {
        spawn_revision_worker(state.clone())
    };
    let _wake_word = if state.options.no_hotkey {
        None
    } else {
        spawn_wake_word_worker(state.clone())
    };
    println!("[zenny] Listening on http://{address}:{port}");
    axum::serve(listener, build_router(state))
        .with_graceful_shutdown(shutdown)
        .await
        .map_err(|error| error.to_string())
}

/// Same precedence as the C++ service: an explicit file, the legacy in-root
/// directory, then the per-user data directory.
fn resolve_config_path(options: &ServiceOptions) -> PathBuf {
    options.config_file.clone().unwrap_or_else(|| {
        let legacy_dir = options.root.join("zenny-data");
        if legacy_dir.is_dir() {
            legacy_dir.join("config.json")
        } else {
            app_data_dir().join("config.json")
        }
    })
}

/// Model directory: the configured models root, falling back to the per-user
/// data directory when the model was downloaded there.
pub(crate) fn resolve_model_dir(options: &ServiceOptions, name: &str) -> PathBuf {
    let primary = options
        .models_dir
        .clone()
        .unwrap_or_else(|| options.root.join("models"))
        .join(name);
    if primary.is_dir() {
        primary
    } else {
        options
            .fallback_models_dir
            .clone()
            .unwrap_or_else(|| app_data_dir().join("models"))
            .join(name)
    }
}

fn open_store(options: &ServiceOptions, config_path: &Path) -> Result<ConfigStore, String> {
    let defaults_path = options
        .root
        .join("resources")
        .join("misc")
        .join("config.json");
    let store = if defaults_path.is_file() {
        ConfigStore::from_files(defaults_path, config_path)
    } else {
        let defaults: Value = serde_json::from_str(DEFAULT_CONFIG_JSON)
            .map_err(|error| format!("invalid embedded default configuration: {error}"))?;
        ConfigStore::from_defaults(defaults, config_path)
    };
    store.load().map_err(|error| error.to_string())?;
    Ok(store)
}

/// Registers the configured trigger hotkey and toggles recording on press.
///
/// Registration failures are reported through `GET /api/recording`
/// (`hotkey_error`) instead of aborting startup, like the C++ service.
pub(in crate::service) fn spawn_hotkey_worker(
    state: ServiceState,
) -> Option<zenny_platform::hotkey::HotkeyListener> {
    let shortcut = state.store.trigger_hotkey();
    if shortcut.is_empty() {
        return None;
    }
    let (sender, receiver) = std::sync::mpsc::channel();
    let listener = match zenny_platform::hotkey::HotkeyListener::register(&shortcut, move || {
        let _ = sender.send(());
    }) {
        Ok(listener) => listener,
        Err(error) => {
            state.recording.set_hotkey_error(&error);
            return None;
        }
    };
    std::thread::spawn(move || {
        for () in receiver {
            state.handle_hotkey_press();
        }
    });
    Some(listener)
}

/// Registers the revision hotkey, which rewrites the focused selection.
fn spawn_revision_worker(state: ServiceState) -> Option<zenny_platform::hotkey::HotkeyListener> {
    let shortcut = state
        .store
        .document()
        .get("settings")
        .and_then(|settings| settings.get("revisionHotkey"))
        .and_then(serde_json::Value::as_str)
        .unwrap_or_default()
        .to_owned();
    if shortcut.is_empty() {
        return None;
    }
    let (sender, receiver) = std::sync::mpsc::channel();
    let listener = match zenny_platform::hotkey::HotkeyListener::register(&shortcut, move || {
        let _ = sender.send(());
    }) {
        Ok(listener) => listener,
        Err(error) => {
            state.recording.set_revision_hotkey_error(&error);
            return None;
        }
    };
    std::thread::spawn(move || {
        for () in receiver {
            let _ = state.revise_selection();
        }
    });
    Some(listener)
}

/// Starts wake word listening when it is enabled and the model is installed.
/// A detection starts a recording, like the trigger hotkey; samples are
/// ignored while a recording runs, like the C++ `refreshWakeWord`.
fn spawn_wake_word_worker(state: ServiceState) -> Option<crate::wake_word::WakeWordService> {
    let config = crate::wake_word::wake_word_config(&state.store.document(), &state.options)?;
    let paused_state = state.clone();
    match crate::wake_word::WakeWordService::start_gated(
        &config,
        move |_keyword| {
            if !state.recording.snapshot().recording {
                state.handle_hotkey_press();
            }
        },
        move || paused_state.recording.snapshot().recording,
    ) {
        Ok(service) => {
            println!("[zenny] Listening for wake word: {}", config.wake_word);
            Some(service)
        }
        Err(error) => {
            eprintln!("[zenny] wake word unavailable: {error}");
            None
        }
    }
}

async fn shutdown_signal() {
    let _ = tokio::signal::ctrl_c().await;
}
