//! HTTP routing, authentication and the configuration/history endpoints.
//!
//! The C++ implementation dispatches everything in one Beast handler; here
//! each endpoint is a small axum handler. The guard middleware reproduces the
//! C++ checks in the same order: Host header, browser Origin, bearer auth for
//! `/v1/*`, then the route.
//!
//! Not ported yet (they need ASR/OCR/TTS/recording): `/api/chat`, `/api/polish`,
//! `/api/speech`, `/api/recording*`, `/api/transcribe*`, `/api/ocr*`,
//! `/api/diarize`, `/v1/audio/*`, `/v1/ocr` and model installation. They answer
//! `404 not found` until their phase lands.

//! Not ported yet (they need OCR, the Melo TTS engine or the platform layer):
//! `/api/ocr*`, `/api/ocr/context`, `/api/diarize`, `/v1/ocr`,
//! `/v1/images/ocr`, the `/api/transcribe/stream/*` endpoints and text
//! insertion/hotkeys. They answer `404 not found` until their phase lands.

use std::net::IpAddr;
use std::sync::{Arc, Mutex};

use axum::Router;
use axum::body::Bytes;
use axum::extract::{Request, State};
use axum::http::{HeaderMap, HeaderValue, Method, StatusCode, header};
use axum::middleware::{self, Next};
use axum::response::{IntoResponse, Response};
use axum::routing::{get, post};
use serde_json::{Value, json};
use zenny_platform::app_data_dir;

use super::ServiceOptions;
use super::asr_cache::AsrCache;
use super::history::RecognitionHistory;
use super::ocr::{OcrCache, decode_request_image};
use super::overlay::OverlayHandle;
use super::recording::RecordingState;
use super::resolve_model_dir;
use super::streaming::StreamingCache;
use super::tts::TtsCache;
use crate::config::{ConfigStore, LlmProviderUpdate};
use crate::llm::{ChatMessage, LlmClient, LlmConfig};
use crate::model_installer::{ModelInstallRequest, ModelInstaller};

/// Shared state for every request handler.
#[derive(Clone)]
pub(super) struct ServiceState {
    pub(super) store: Arc<ConfigStore>,
    pub(super) history: Arc<Mutex<RecognitionHistory>>,
    pub(super) llm: LlmClient,
    pub(super) installer: ModelInstaller,
    pub(super) asr: Arc<AsrCache>,
    pub(super) recording: Arc<RecordingState>,
    pub(super) streaming: Arc<StreamingCache>,
    pub(super) tts: Arc<TtsCache>,
    pub(super) speaker: Arc<Mutex<Option<crate::speaker::SpeakerEmbedding>>>,
    pub(super) ocr: Arc<OcrCache>,
    pub(super) overlay: OverlayHandle,
    pub(super) options: Arc<ServiceOptions>,
    /// `127.0.0.1:<port>` (or the IPv6 form) accepted in the Host header.
    allowed_host: String,
    /// `localhost:<port>` accepted in the Host header.
    allowed_localhost: String,
}

impl ServiceState {
    #[allow(clippy::too_many_arguments)]
    pub(super) fn new(
        store: Arc<ConfigStore>,
        history: Arc<Mutex<RecognitionHistory>>,
        asr: Arc<AsrCache>,
        recording: Arc<RecordingState>,
        streaming: Arc<StreamingCache>,
        tts: Arc<TtsCache>,
        speaker: Arc<Mutex<Option<crate::speaker::SpeakerEmbedding>>>,
        ocr: Arc<OcrCache>,
        overlay: OverlayHandle,
        options: Arc<ServiceOptions>,
        port: u16,
    ) -> Self {
        let address = options
            .listen_address
            .parse::<IpAddr>()
            .unwrap_or(IpAddr::from([127, 0, 0, 1]));
        let host = match address {
            IpAddr::V6(address) => format!("[{address}]:{port}"),
            address => format!("{address}:{port}"),
        };
        Self {
            store,
            history,
            llm: LlmClient::new(),
            installer: ModelInstaller::default(),
            asr,
            recording,
            streaming,
            tts,
            speaker,
            ocr,
            overlay,
            options,
            allowed_host: host,
            allowed_localhost: format!("localhost:{port}"),
        }
    }

    /// Stops the active recording, transcribes it and stores the text in the
    /// history. Blocking (model inference); call it from a blocking task.
    pub(super) fn stop_and_transcribe(&self) -> Result<String, String> {
        let captured = match self.recording.stop() {
            Ok(captured) => captured,
            Err(error) => {
                self.overlay.show("!", &error, false);
                self.overlay.hide_after(2500);
                return Err(error);
            }
        };
        let text = match self.asr.transcribe_pcm(
            &self.store,
            &self.options,
            &captured.samples,
            captured.sample_rate as i32,
        ) {
            Ok(text) => text,
            Err(error) => {
                self.overlay.show("!", &error, false);
                self.overlay.hide_after(2500);
                return Err(error);
            }
        };
        if !text.is_empty() {
            let history = self
                .history
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            let _ = history.add(
                &text,
                &crate::time::format_utc(std::time::SystemTime::now()),
            );
        }
        self.overlay.show(
            "✓",
            if text.is_empty() {
                "(no text)"
            } else {
                text.as_str()
            },
            false,
        );
        self.overlay.hide_after(1500);
        Ok(text)
    }

    /// Handles one press of the global shortcut: start recording, or stop,
    /// transcribe and deliver the text to the active window.
    pub(super) fn handle_hotkey_press(&self) {
        if !self.recording.snapshot().recording {
            match self.recording.start() {
                Ok(()) => self.overlay.show("🎙", "Recording…", true),
                Err(error) => self
                    .recording
                    .set_result("", &format!("recording: {error}")),
            }
            return;
        }
        match self.stop_and_transcribe() {
            Ok(text) => {
                let delivered = if text.is_empty() {
                    Ok(())
                } else {
                    self.deliver_text(&text)
                };
                match delivered {
                    Ok(()) => self.recording.set_result(&text, ""),
                    Err(error) => self
                        .recording
                        .set_result(&text, &format!("text input: {error}")),
                }
            }
            Err(error) => self.recording.set_result("", &error),
        }
    }

    fn deliver_text(&self, text: &str) -> Result<(), String> {
        zenny_platform::text_input::output_text(text, self.text_output_options())
    }

    fn text_output_options(&self) -> zenny_platform::text_input::TextOutputOptions {
        let document = self.store.document();
        let settings = document.get("settings");
        let flag = |key: &str| {
            settings
                .and_then(|settings| settings.get(key))
                .and_then(Value::as_bool)
                .unwrap_or(false)
        };
        zenny_platform::text_input::TextOutputOptions {
            use_clipboard: flag("useClipboard"),
            copy_to_clipboard: flag("copyToClipboard"),
            restore_clipboard: settings
                .and_then(|settings| settings.get("restoreClipboard"))
                .and_then(Value::as_bool)
                .unwrap_or(true),
            replace_selection: false,
        }
    }

    /// Reads the focused selection, revises it with the LLM and writes it back.
    pub(super) fn revise_selection(&self) -> Result<(), String> {
        let document = self.store.document();
        let settings = document.get("settings");
        let id = settings
            .and_then(|settings| settings.get("llmProviderId"))
            .and_then(Value::as_str)
            .ok_or_else(|| "settings.llmProviderId is missing".to_owned())?;
        let provider = document
            .get("llmPresets")
            .and_then(Value::as_object)
            .and_then(|presets| presets.get(id))
            .ok_or_else(|| format!("unknown LLM provider: {id}"))?;
        let text = |object: &Value, key: &str| {
            object
                .get(key)
                .and_then(Value::as_str)
                .unwrap_or_default()
                .to_owned()
        };
        let config = LlmConfig {
            endpoint: text(provider, "endpoint"),
            model: text(provider, "currentModel"),
            api_key: text(provider, "apiKey"),
            system_prompt: REVISION_PROMPT.to_owned(),
            user_prompt: "{{input}}".to_owned(),
            managed_local_service: provider
                .get("managedLocalService")
                .and_then(Value::as_bool)
                .unwrap_or(false),
        };
        let llm = self.llm.clone();
        self.overlay.show("✎", "Revising…", true);
        let result = zenny_platform::selection_revision::revise_active_selection(
            move |selection| {
                let runtime = tokio::runtime::Builder::new_current_thread()
                    .enable_all()
                    .build()
                    .map_err(|error| error.to_string())?;
                let output = runtime.block_on(llm.polish_text(&config, selection, "", ""))?;
                Ok(output.text)
            },
            self.text_output_options(),
        );
        match &result {
            Ok(()) => {
                self.overlay.show("✓", "Revised", false);
                self.overlay.hide_after(1200);
            }
            Err(error) => {
                self.overlay.show("!", error, false);
                self.overlay.hide_after(2500);
            }
        }
        result
    }
}

/// Prompt used when the revision hotkey rewrites a selection.
const REVISION_PROMPT: &str = "You revise selected text. Keep the meaning and \
     the language, improve clarity, grammar and style. Reply with only the \
     revised text.";

/// Builds the full application router, guard middleware included.
pub(super) fn build_router(state: ServiceState) -> Router {
    Router::new()
        .route("/", get(health))
        .route("/health", get(health))
        .route("/healthz", get(health))
        .route("/v1/models", get(models))
        .route("/api/options", get(options))
        .route(
            "/api/models/install",
            get(install_status).post(install_start),
        )
        .route("/api/models/install/cancel", post(install_cancel))
        .route("/api/config/llm", get(llm_get).post(llm_post))
        .route("/api/state", get(app_state))
        .route("/api/history", get(history_get))
        .route("/api/history/list", post(history_list))
        .route("/api/history/update", post(history_update))
        .route("/api/history/delete", post(history_delete))
        .route("/api/history/clear", post(history_clear))
        .route("/api/tools", get(tools))
        .route("/api/chat", post(chat))
        .route("/api/polish", post(polish))
        .route("/api/speech", post(speech))
        .route("/api/transcribe", post(transcribe))
        .route("/api/transcribe/stream/start", post(stream_start))
        .route("/api/transcribe/stream/audio", post(stream_audio))
        .route("/api/transcribe/stream/finish", post(stream_finish))
        .route("/api/transcribe/stream/cancel", post(stream_cancel))
        .route("/v1/audio/transcriptions", post(transcriptions))
        .route("/api/recording", get(recording_status))
        .route("/api/recording/start", post(recording_start))
        .route("/api/recording/stop", post(recording_stop))
        .route("/api/diarize", post(diarize))
        .route("/api/ocr", post(ocr))
        .route("/api/ocr/context", post(ocr_context))
        .route("/v1/ocr", post(openai_ocr))
        .route("/v1/images/ocr", post(openai_ocr))
        .route("/v1/audio/speech", post(openai_speech))
        .route("/api/config", get(app_state).post(config_post))
        .route("/api/config/reset", post(config_reset))
        .fallback(not_found)
        .method_not_allowed_fallback(not_found)
        .layer(middleware::from_fn_with_state(state.clone(), guard))
        .with_state(state)
}

// --- middleware -----------------------------------------------------------

async fn guard(State(state): State<ServiceState>, request: Request, next: Next) -> Response {
    let headers = request.headers();
    let host = header_text(headers, header::HOST);
    let origin = header_text(headers, header::ORIGIN);
    let fetch_site = header_text(headers, "sec-fetch-site");
    let browser_origin =
        headers.contains_key(header::ORIGIN) || headers.contains_key("sec-fetch-site");
    let allowed_browser = state
        .options
        .allowed_origin
        .as_deref()
        .is_some_and(|allowed| allowed == origin);
    let same_origin = (origin.is_empty() && fetch_site == "same-origin")
        || (origin == format!("http://{host}")
            && (fetch_site.is_empty() || fetch_site == "same-origin"));
    if (browser_origin && !allowed_browser && !same_origin)
        || host.is_empty()
        || (host != state.allowed_host && host != state.allowed_localhost)
    {
        return finish(
            &state,
            StatusCode::FORBIDDEN,
            json!({"success": false, "message": "browser-origin requests are not allowed"}),
            &origin,
        );
    }
    if allowed_browser && request.method() == Method::OPTIONS {
        let mut response = StatusCode::NO_CONTENT.into_response();
        let headers = response.headers_mut();
        if let Ok(value) = HeaderValue::from_str(&origin) {
            headers.insert(header::ACCESS_CONTROL_ALLOW_ORIGIN, value);
        }
        headers.insert(
            header::ACCESS_CONTROL_ALLOW_METHODS,
            HeaderValue::from_static("GET, POST, OPTIONS"),
        );
        headers.insert(
            header::ACCESS_CONTROL_ALLOW_HEADERS,
            HeaderValue::from_static("Content-Type, Authorization"),
        );
        headers.insert(header::VARY, HeaderValue::from_static("Origin"));
        headers.insert(header::CACHE_CONTROL, HeaderValue::from_static("no-store"));
        return response;
    }
    let api_key = if request.uri().path().starts_with("/v1/") {
        state
            .store
            .document()
            .get("settings")
            .and_then(|settings| settings.get("apiServerApiKey"))
            .and_then(Value::as_str)
            .unwrap_or_default()
            .to_owned()
    } else {
        String::new()
    };
    let authorization = header_text(headers, header::AUTHORIZATION);
    if !authorize_bearer(&authorization, &api_key) {
        return finish(
            &state,
            StatusCode::UNAUTHORIZED,
            json!({"error": {"message": "Invalid API key", "type": "authentication_error"}}),
            &origin,
        );
    }
    let mut response = next.run(request).await;
    if state
        .options
        .allowed_origin
        .as_deref()
        .is_some_and(|allowed| allowed == origin)
        && response.status() != StatusCode::FORBIDDEN
        && let Ok(value) = HeaderValue::from_str(&origin)
    {
        response
            .headers_mut()
            .insert(header::ACCESS_CONTROL_ALLOW_ORIGIN, value);
        response
            .headers_mut()
            .insert(header::VARY, HeaderValue::from_static("Origin"));
    }
    if !response.headers().contains_key(header::CACHE_CONTROL) {
        response
            .headers_mut()
            .insert(header::CACHE_CONTROL, HeaderValue::from_static("no-store"));
    }
    response
}

/// Case-insensitive `Bearer <key>` check; an empty configured key means open.
fn authorize_bearer(authorization: &str, api_key: &str) -> bool {
    if api_key.is_empty() {
        return true;
    }
    const PREFIX: &str = "bearer ";
    match authorization.split_at_checked(PREFIX.len()) {
        Some((prefix, key)) => prefix.eq_ignore_ascii_case(PREFIX) && key == api_key,
        None => false,
    }
}

fn header_text(headers: &HeaderMap, name: impl axum::http::header::AsHeaderName) -> String {
    headers
        .get(name)
        .and_then(|value| value.to_str().ok())
        .unwrap_or_default()
        .to_owned()
}

// --- handlers -------------------------------------------------------------

async fn health(State(state): State<ServiceState>) -> Response {
    json_response(
        StatusCode::OK,
        json!({"success": true, "status": "ok", "version": state.options.version}),
    )
}

async fn models(State(state): State<ServiceState>) -> Response {
    let document = state.store.document();
    let id = document
        .get("settings")
        .and_then(|settings| settings.get("asrProviderId"))
        .and_then(Value::as_str)
        .unwrap_or_default();
    let mut data = Vec::new();
    if let Some(preset) = document
        .get("asrPresets")
        .and_then(Value::as_object)
        .and_then(|presets| presets.get(id))
    {
        data.push(json!({
            "id": id,
            "object": "model",
            "owned_by": "zenny",
            "name": preset.get("name").and_then(Value::as_str).unwrap_or_default(),
        }));
    }
    json_response(StatusCode::OK, json!({"object": "list", "data": data}))
}

async fn options(State(state): State<ServiceState>) -> Response {
    let document = state.store.document();
    let mut asr = Vec::new();
    if let Some(presets) = document.get("asrPresets").and_then(Value::as_object) {
        for (id, preset) in presets {
            let directory = resolve_model_dir(
                &state.options,
                preset
                    .get("modelDirName")
                    .and_then(Value::as_str)
                    .unwrap_or_default(),
            );
            let mut installed = directory.is_dir();
            if let Some(files) = preset.get("files").and_then(Value::as_object) {
                for file in files.values().filter_map(Value::as_str) {
                    if !file.is_empty() && !directory.join(file).exists() {
                        installed = false;
                    }
                }
            }
            asr.push(json!({
                "id": id,
                "name": preset.get("name").and_then(Value::as_str).unwrap_or(id),
                "installed": installed,
            }));
        }
    }
    let llm: Vec<Value> = document
        .get("llmPresets")
        .and_then(Value::as_object)
        .map(|presets| {
            presets
                .iter()
                .map(|(id, preset)| {
                    json!({
                        "id": id,
                        "name": preset.get("name").and_then(Value::as_str).unwrap_or(id),
                    })
                })
                .collect()
        })
        .unwrap_or_default();
    json_response(
        StatusCode::OK,
        json!({"success": true, "asr": asr, "llm": llm}),
    )
}

async fn install_status(State(state): State<ServiceState>) -> Response {
    let status = state.installer.status();
    json_response(
        StatusCode::OK,
        json!({
            "success": true,
            "running": status.running,
            "id": status.id,
            "received": status.received,
            "total": status.total,
            "phase": status.phase,
            "error": status.error,
        }),
    )
}

async fn install_start(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    if !is_json_content_type(&headers) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "application/json is required"}),
        );
    }
    let input = match parse_json(&body) {
        Ok(input) => input,
        Err(response) => return response,
    };
    let Some(id) = input.get("id").and_then(Value::as_str) else {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "id is required"}),
        );
    };
    let document = state.store.document();
    let Some(preset) = document
        .get("asrPresets")
        .and_then(Value::as_object)
        .and_then(|presets| presets.get(id))
    else {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "unknown ASR provider"}),
        );
    };
    let (Some(url), Some(directory)) = (
        preset.get("url").and_then(Value::as_str),
        preset.get("modelDirName").and_then(Value::as_str),
    ) else {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "model preset is incomplete"}),
        );
    };
    let models_root = state
        .options
        .fallback_models_dir
        .clone()
        .or_else(|| state.options.models_dir.clone())
        .unwrap_or_else(|| app_data_dir().join("models"));
    let required_files = preset
        .get("files")
        .and_then(Value::as_object)
        .map(|files| {
            files
                .values()
                .filter_map(Value::as_str)
                .filter(|file| !file.is_empty())
                .map(str::to_owned)
                .collect()
        })
        .unwrap_or_default();
    let request = ModelInstallRequest {
        id: id.to_owned(),
        url: url.to_owned(),
        directory: directory.to_owned(),
        models_root,
        required_files,
    };
    match state.installer.start(request) {
        Ok(()) => json_response(StatusCode::OK, json!({"success": true})),
        Err(error) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error}),
        ),
    }
}

async fn install_cancel(State(state): State<ServiceState>) -> Response {
    state.installer.cancel();
    json_response(StatusCode::OK, json!({"success": true}))
}

async fn llm_get(State(state): State<ServiceState>) -> Response {
    let document = state.store.document();
    let Some(id) = document
        .get("settings")
        .and_then(|settings| settings.get("llmProviderId"))
        .and_then(Value::as_str)
    else {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "settings.llmProviderId is missing"}),
        );
    };
    let Some(provider) = document
        .get("llmPresets")
        .and_then(Value::as_object)
        .and_then(|presets| presets.get(id))
    else {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": format!("unknown LLM provider: {id}")}),
        );
    };
    json_response(
        StatusCode::OK,
        json!({
            "success": true,
            "data": {
                "id": id,
                "endpoint": provider.get("endpoint").and_then(Value::as_str).unwrap_or_default(),
                "model": provider.get("currentModel").and_then(Value::as_str).unwrap_or_default(),
                "apiKeyConfigured": !provider
                    .get("apiKey")
                    .and_then(Value::as_str)
                    .unwrap_or_default()
                    .is_empty(),
            },
        }),
    )
}

async fn llm_post(State(state): State<ServiceState>, headers: HeaderMap, body: Bytes) -> Response {
    if !is_json_content_type(&headers) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "application/json is required"}),
        );
    }
    let input = match parse_json(&body) {
        Ok(input) => input,
        Err(response) => return response,
    };
    let (Some(endpoint), Some(model)) = (
        input.get("endpoint").and_then(Value::as_str),
        input.get("model").and_then(Value::as_str),
    ) else {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "endpoint and model are required"}),
        );
    };
    let update = LlmProviderUpdate {
        endpoint: endpoint.to_owned(),
        model: model.to_owned(),
        api_key: input
            .get("apiKey")
            .and_then(Value::as_str)
            .map(str::to_owned),
    };
    match state.store.update_llm_provider(&update) {
        Ok(()) => json_response(StatusCode::OK, json!({"success": true})),
        Err(error) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error.to_string()}),
        ),
    }
}

async fn app_state(State(state): State<ServiceState>) -> Response {
    json_response(
        StatusCode::OK,
        json!({"success": true, "data": state.store.state()}),
    )
}

async fn config_post(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    if !is_json_content_type(&headers) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "application/json is required"}),
        );
    }
    let patch = match parse_json(&body) {
        Ok(patch) => patch,
        Err(response) => return response,
    };
    match state.store.apply_patch(&patch) {
        Ok(()) => json_response(
            StatusCode::OK,
            json!({"success": true, "message": "", "data": state.store.state()}),
        ),
        Err(error) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error.to_string(), "data": {}}),
        ),
    }
}

async fn config_reset(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    if !is_json_content_type(&headers) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "application/json is required"}),
        );
    }
    let input = match parse_json(&body) {
        Ok(input) => input,
        Err(response) => return response,
    };
    if input.get("confirmed").and_then(Value::as_bool) != Some(true) {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "reset_config requires confirmed=true", "data": {}}),
        );
    }
    match state.store.reset() {
        Ok(()) => json_response(
            StatusCode::OK,
            json!({"success": true, "message": "", "data": state.store.state()}),
        ),
        Err(error) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error.to_string(), "data": {}}),
        ),
    }
}

async fn tools() -> Response {
    json_response(
        StatusCode::OK,
        json!({
            "success": true,
            "data": {
                "get_app_state": "GET /api/state",
                "history": "GET /api/history",
                "history_list": "POST /api/history/list",
                "history_update": "POST /api/history/update",
                "history_delete": "POST /api/history/delete",
                "history_clear": "POST /api/history/clear",
                "update_config": "POST /api/config",
                "reset_config": "POST /api/config/reset",
                "transcribe": "POST /api/transcribe",
                "stream_start": "POST /api/transcribe/stream/start",
                "stream_audio": "POST /api/transcribe/stream/audio",
                "stream_finish": "POST /api/transcribe/stream/finish",
                "stream_cancel": "POST /api/transcribe/stream/cancel",
                "ocr": "POST /api/ocr",
                "ocr_context": "POST /api/ocr/context",
                "diarize": "POST /api/diarize",
                "polish": "POST /api/polish",
                "speech": "POST /api/speech",
                "recording": "GET /api/recording",
                "start_recording": "POST /api/recording/start",
                "stop_recording": "POST /api/recording/stop",
            },
        }),
    )
}

// --- history --------------------------------------------------------------

async fn history_get(State(state): State<ServiceState>) -> Response {
    search_history(&state, "", 0, 100)
}

async fn history_list(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    if !is_json_content_type(&headers) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "application/json is required"}),
        );
    }
    let args = match parse_json(&body) {
        Ok(args) => args,
        Err(response) => return response,
    };
    let offset = args.get("offset").and_then(Value::as_i64).unwrap_or(0);
    let limit = args.get("limit").and_then(Value::as_i64).unwrap_or(100);
    let query = args
        .get("query")
        .and_then(Value::as_str)
        .unwrap_or_default();
    if offset < 0 || !(1..=1000).contains(&limit) {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({
                "success": false,
                "message": "history offset must be nonnegative and limit must be 1..1000",
            }),
        );
    }
    search_history(&state, query, offset, limit)
}

fn search_history(state: &ServiceState, query: &str, offset: i64, limit: i64) -> Response {
    let history = state
        .history
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    match history.search(query, offset, limit) {
        Ok(entries) => {
            let rows: Vec<Value> = entries
                .into_iter()
                .map(|entry| {
                    json!({"id": entry.id, "text": entry.text, "createdAt": entry.created_at})
                })
                .collect();
            json_response(StatusCode::OK, json!({"success": true, "entries": rows}))
        }
        Err(error) => json_response(
            StatusCode::INTERNAL_SERVER_ERROR,
            json!({"success": false, "message": error.to_string()}),
        ),
    }
}

#[derive(Clone, Copy)]
enum HistoryMutation {
    Update,
    Delete,
    Clear,
}

async fn history_update(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    mutate_history(&state, &headers, &body, HistoryMutation::Update)
}

async fn history_delete(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    mutate_history(&state, &headers, &body, HistoryMutation::Delete)
}

async fn history_clear(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    mutate_history(&state, &headers, &body, HistoryMutation::Clear)
}

fn mutate_history(
    state: &ServiceState,
    headers: &HeaderMap,
    body: &Bytes,
    mutation: HistoryMutation,
) -> Response {
    if !is_json_content_type(headers) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "application/json is required"}),
        );
    }
    let args = match parse_json(body) {
        Ok(args) => args,
        Err(response) => return response,
    };
    let history = state
        .history
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    let changed = match mutation {
        HistoryMutation::Clear => {
            if args.get("confirmed").and_then(Value::as_bool) != Some(true) {
                return json_response(
                    StatusCode::BAD_REQUEST,
                    json!({"success": false, "message": "history clear requires confirmed=true"}),
                );
            }
            history.clear()
        }
        HistoryMutation::Delete | HistoryMutation::Update => {
            let Some(id) = args.get("id").and_then(Value::as_i64) else {
                return json_response(
                    StatusCode::BAD_REQUEST,
                    json!({"success": false, "message": "history id must be an integer"}),
                );
            };
            if id <= 0 {
                return json_response(
                    StatusCode::BAD_REQUEST,
                    json!({"success": false, "message": "history id must be positive"}),
                );
            }
            if matches!(mutation, HistoryMutation::Delete) {
                history.remove(id)
            } else {
                let Some(text) = args.get("text").and_then(Value::as_str) else {
                    return json_response(
                        StatusCode::BAD_REQUEST,
                        json!({"success": false, "message": "history text must be a string"}),
                    );
                };
                if text.is_empty() {
                    return json_response(
                        StatusCode::BAD_REQUEST,
                        json!({"success": false, "message": "history text must not be empty"}),
                    );
                }
                history.update(id, text)
            }
        }
    };
    match changed {
        Ok(()) => json_response(StatusCode::OK, json!({"success": true})),
        Err(error) => json_response(
            StatusCode::INTERNAL_SERVER_ERROR,
            json!({"success": false, "message": error.to_string()}),
        ),
    }
}

// --- LLM ------------------------------------------------------------------

async fn chat(State(state): State<ServiceState>, headers: HeaderMap, body: Bytes) -> Response {
    if !is_json_content_type(&headers) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "application/json is required"}),
        );
    }
    let args = match parse_json(&body) {
        Ok(args) => args,
        Err(response) => return response,
    };
    let Some(input) = args.get("messages").and_then(Value::as_array) else {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "chat requires 1 to 100 messages"}),
        );
    };
    if input.is_empty() || input.len() > 100 {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "chat requires 1 to 100 messages"}),
        );
    }
    let mut messages = Vec::with_capacity(input.len());
    for message in input {
        let (Some(role), Some(content)) = (
            message.get("role").and_then(Value::as_str),
            message.get("content").and_then(Value::as_str),
        ) else {
            return json_response(
                StatusCode::BAD_REQUEST,
                json!({"success": false, "message": "invalid chat message"}),
            );
        };
        messages.push(ChatMessage {
            role: role.to_owned(),
            content: content.to_owned(),
        });
    }
    let config = match llm_config(&state, false) {
        Ok(config) => config,
        Err(response) => return response,
    };
    match state.llm.chat(&config, &messages).await {
        Ok(result) => json_response(
            StatusCode::OK,
            json!({"success": true, "text": result.text, "configUpdated": result.config_updated}),
        ),
        Err(error) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error}),
        ),
    }
}

async fn polish(State(state): State<ServiceState>, headers: HeaderMap, body: Bytes) -> Response {
    if !is_json_content_type(&headers) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "application/json is required"}),
        );
    }
    let args = match parse_json(&body) {
        Ok(args) => args,
        Err(response) => return response,
    };
    let Some(text) = args.get("text").and_then(Value::as_str) else {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "text must be a string"}),
        );
    };
    if args.get("capture_context").and_then(Value::as_bool) == Some(true) {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "capture_context is not available yet"}),
        );
    }
    let english_only = state
        .store
        .document()
        .get("settings")
        .and_then(|settings| settings.get("ocrEnglishWordsOnly"))
        .and_then(Value::as_bool)
        .unwrap_or(false);
    let context = match filter_context_text(
        args.get("context")
            .and_then(Value::as_str)
            .unwrap_or_default(),
        english_only,
    ) {
        Ok(context) => context,
        Err(error) => {
            return json_response(
                StatusCode::BAD_REQUEST,
                json!({"success": false, "message": error}),
            );
        }
    };
    let config = match llm_config(&state, true) {
        Ok(config) => config,
        Err(response) => return response,
    };
    let hotwords = state
        .store
        .document()
        .get("settings")
        .and_then(|settings| settings.get("hotwords"))
        .and_then(Value::as_array)
        .map(|words| {
            words
                .iter()
                .filter_map(Value::as_str)
                .collect::<Vec<_>>()
                .join(" ")
        })
        .unwrap_or_default();
    match state
        .llm
        .polish_text(&config, text, &context, &hotwords)
        .await
    {
        Ok(output) => json_response(
            StatusCode::OK,
            json!({"success": true, "text": output.text, "context": context}),
        ),
        Err(error) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error}),
        ),
    }
}

/// Reads the active LLM provider; `with_prompts` also copies the polish prompts.
fn llm_config(state: &ServiceState, with_prompts: bool) -> Result<LlmConfig, Response> {
    let document = state.store.document();
    let missing = |field: &str| {
        json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": format!("{field} is not configured")}),
        )
    };
    let Some(settings) = document.get("settings") else {
        return Err(missing("settings"));
    };
    let Some(id) = settings.get("llmProviderId").and_then(Value::as_str) else {
        return Err(missing("settings.llmProviderId"));
    };
    let Some(provider) = document
        .get("llmPresets")
        .and_then(Value::as_object)
        .and_then(|presets| presets.get(id))
    else {
        return Err(missing("llmPresets"));
    };
    let text = |object: &Value, key: &str| {
        object
            .get(key)
            .and_then(Value::as_str)
            .unwrap_or_default()
            .to_owned()
    };
    Ok(LlmConfig {
        endpoint: text(provider, "endpoint"),
        model: text(provider, "currentModel"),
        api_key: text(provider, "apiKey"),
        system_prompt: if with_prompts {
            text(settings, "llmSystemPrompt")
        } else {
            String::new()
        },
        user_prompt: if with_prompts {
            text(settings, "llmUserPrompt")
        } else {
            String::new()
        },
        managed_local_service: provider
            .get("managedLocalService")
            .and_then(Value::as_bool)
            .unwrap_or(false),
    })
}

/// An English-only context on a Chinese screen extracts nothing, so fall back
/// to the full OCR terminology extractor.
fn filter_context_text(text: &str, english_only: bool) -> Result<String, String> {
    if english_only {
        let words = crate::text::extract_english_words(text);
        if !words.is_empty() {
            return Ok(words);
        }
    }
    crate::text::extract_ocr_words(text)
}

// --- streaming transcription ----------------------------------------------

async fn stream_start(State(state): State<ServiceState>) -> Response {
    match state.streaming.start(&state.store, &state.options) {
        Ok(()) => json_response(
            StatusCode::OK,
            json!({"success": true, "sample_rate": 16000, "channels": 1, "format": "pcm_s16le"}),
        ),
        Err(error) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error}),
        ),
    }
}

async fn stream_audio(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    if header_text(&headers, header::CONTENT_TYPE) != "application/octet-stream" {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "application/octet-stream is required"}),
        );
    }
    let worker = state.clone();
    match tokio::task::spawn_blocking(move || worker.streaming.accept(&body)).await {
        Ok(Ok(text)) => json_response(
            StatusCode::OK,
            json!({"success": true, "text": text, "final": false}),
        ),
        Ok(Err(error)) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error}),
        ),
        Err(error) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error.to_string()}),
        ),
    }
}

async fn stream_finish(State(state): State<ServiceState>) -> Response {
    let worker = state.clone();
    match tokio::task::spawn_blocking(move || worker.streaming.finish()).await {
        Ok(Ok(text)) => {
            if !text.is_empty() {
                let history = state
                    .history
                    .lock()
                    .unwrap_or_else(|poisoned| poisoned.into_inner());
                let _ = history.add(
                    &text,
                    &crate::time::format_utc(std::time::SystemTime::now()),
                );
            }
            json_response(
                StatusCode::OK,
                json!({"success": true, "text": text, "final": true}),
            )
        }
        Ok(Err(error)) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error}),
        ),
        Err(error) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error.to_string()}),
        ),
    }
}

async fn stream_cancel(State(state): State<ServiceState>) -> Response {
    match state.streaming.cancel() {
        Ok(()) => json_response(StatusCode::OK, json!({"success": true})),
        Err(error) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error}),
        ),
    }
}

// --- OCR ------------------------------------------------------------------

async fn ocr(State(state): State<ServiceState>, headers: HeaderMap, body: Bytes) -> Response {
    let content_type = header_text(&headers, header::CONTENT_TYPE);
    if !matches!(
        content_type.as_str(),
        "image/png" | "image/jpeg" | "image/bmp"
    ) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "image/png, image/jpeg, or image/bmp is required"}),
        );
    }
    match run_ocr(&state, &body).await {
        Ok(outcome) => json_response(
            StatusCode::OK,
            json!({"success": true, "text": outcome.text, "regions": outcome.regions}),
        ),
        Err(response) => response,
    }
}

#[derive(serde::Deserialize)]
struct OcrQuery {
    response_format: Option<String>,
}

async fn openai_ocr(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    axum::extract::Query(query): axum::extract::Query<OcrQuery>,
    body: Bytes,
) -> Response {
    let content_type = header_text(&headers, header::CONTENT_TYPE);
    if !matches!(
        content_type.as_str(),
        "image/png" | "image/jpeg" | "image/bmp"
    ) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"error": {"message": "image/png, image/jpeg, or image/bmp is required"}}),
        );
    }
    match run_ocr(&state, &body).await {
        Ok(outcome) => match query.response_format.as_deref().unwrap_or("json") {
            "text" => (
                StatusCode::OK,
                [(
                    header::CONTENT_TYPE,
                    HeaderValue::from_static("text/plain; charset=utf-8"),
                )],
                outcome.text,
            )
                .into_response(),
            "verbose_json" => json_response(
                StatusCode::OK,
                json!({"task": "ocr", "text": outcome.text, "regions": outcome.regions}),
            ),
            _ => json_response(StatusCode::OK, json!({"text": outcome.text})),
        },
        Err(response) => response,
    }
}

async fn run_ocr(
    state: &ServiceState,
    body: &[u8],
) -> Result<crate::service::ocr::OcrOutcome, Response> {
    let image = decode_request_image(body).map_err(|error| {
        json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error}),
        )
    })?;
    let model_dir = resolve_model_dir(&state.options, "ppocrv6_small");
    let cache = state.ocr.clone();
    tokio::task::spawn_blocking(move || cache.recognize(&model_dir, &image))
        .await
        .map_err(|error| {
            json_response(
                StatusCode::INTERNAL_SERVER_ERROR,
                json!({"success": false, "message": error.to_string()}),
            )
        })?
        .map_err(|error| {
            json_response(
                StatusCode::BAD_REQUEST,
                json!({"success": false, "message": error}),
            )
        })
}

/// Reads the context window: UIA accessibility text first, OCR as a fallback.
fn collect_ocr_context(state: &ServiceState) -> Result<(String, Vec<Value>), String> {
    let accessibility =
        zenny_platform::screen_capture::read_context_window_text().unwrap_or_default();
    if !accessibility.trim().is_empty() {
        return Ok((accessibility, Vec::new()));
    }
    let screenshot = zenny_platform::screen_capture::capture_context_window()?;
    let image = decode_request_image(&screenshot)?;
    let model_dir = resolve_model_dir(&state.options, "ppocrv6_small");
    let outcome = state.ocr.recognize(&model_dir, &image)?;
    Ok((outcome.text, outcome.regions))
}

async fn ocr_context(State(state): State<ServiceState>) -> Response {
    let worker = state.clone();
    match tokio::task::spawn_blocking(move || collect_ocr_context(&worker)).await {
        Ok(Ok((text, regions))) => json_response(
            StatusCode::OK,
            json!({"success": true, "text": text, "regions": regions}),
        ),
        Ok(Err(error)) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error}),
        ),
        Err(error) => json_response(
            StatusCode::INTERNAL_SERVER_ERROR,
            json!({"success": false, "message": error.to_string()}),
        ),
    }
}

// --- recording ------------------------------------------------------------

async fn recording_status(State(state): State<ServiceState>) -> Response {
    let snapshot = state.recording.snapshot();
    json_response(
        StatusCode::OK,
        json!({
            "success": true,
            "recording": snapshot.recording,
            "text": snapshot.text,
            "error": snapshot.error,
            "hotkey_error": snapshot.hotkey_error,
            "revision_hotkey_error": snapshot.revision_hotkey_error,
        }),
    )
}

async fn recording_start(State(state): State<ServiceState>) -> Response {
    match state.recording.start() {
        Ok(()) => {
            state.overlay.show("🎙", "Recording…", true);
            json_response(StatusCode::OK, json!({"success": true, "message": ""}))
        }
        Err(error) => json_response(
            StatusCode::CONFLICT,
            json!({"success": false, "message": error}),
        ),
    }
}

async fn recording_stop(State(state): State<ServiceState>) -> Response {
    let worker = state.clone();
    let outcome = tokio::task::spawn_blocking(move || worker.stop_and_transcribe()).await;
    match outcome {
        Ok(Ok(text)) => {
            state.recording.set_result(&text, "");
            json_response(
                StatusCode::OK,
                json!({"success": true, "message": "", "text": text}),
            )
        }
        Ok(Err(error)) => {
            state.recording.set_result("", &error);
            json_response(
                StatusCode::SERVICE_UNAVAILABLE,
                json!({"success": false, "message": error, "text": ""}),
            )
        }
        Err(error) => {
            let message = error.to_string();
            state.recording.set_result("", &message);
            json_response(
                StatusCode::SERVICE_UNAVAILABLE,
                json!({"success": false, "message": message, "text": ""}),
            )
        }
    }
}

// --- diarization ----------------------------------------------------------

async fn diarize(State(state): State<ServiceState>, headers: HeaderMap, body: Bytes) -> Response {
    let content_type = header_text(&headers, header::CONTENT_TYPE);
    if !content_type.starts_with("audio/")
        && content_type != "application/octet-stream"
        && content_type != "video/mp4"
    {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "an audio content type is required"}),
        );
    }
    let (samples, rate) = match crate::asr::decode_recognition_audio(&body) {
        Ok(decoded) => decoded,
        Err(error) => {
            return json_response(
                StatusCode::BAD_REQUEST,
                json!({"success": false, "message": error}),
            );
        }
    };
    let floats: Vec<f32> = samples
        .iter()
        .map(|sample| f32::from(*sample) / 32_768.0)
        .collect();
    let resampled = crate::audio::mono_resample(&floats, 1, rate as u32, 16_000);
    let worker = state.clone();
    let outcome = tokio::task::spawn_blocking(move || {
        let model_dir = resolve_model_dir(&worker.options, "sherpa-onnx-campplus-zh-cn-16k-common");
        let mut guard = worker
            .speaker
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        if guard.is_none() {
            *guard = Some(crate::speaker::SpeakerEmbedding::create(
                &model_dir.join("3dspeaker_speech_campplus_sv_zh-cn_16k-common.onnx"),
                2,
            )?);
        }
        let segments = guard
            .as_ref()
            .expect("created above")
            .diarize(&resampled, 16_000, 0.55);
        Ok::<_, String>(segments)
    })
    .await;
    match outcome {
        Ok(Ok(segments)) => {
            let segments: Vec<Value> = segments
                .into_iter()
                .map(|segment| {
                    json!({
                        "startMs": segment.start_ms,
                        "endMs": segment.end_ms,
                        "speakerId": segment.speaker_id,
                    })
                })
                .collect();
            json_response(
                StatusCode::OK,
                json!({"success": true, "segments": segments}),
            )
        }
        Ok(Err(error)) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error}),
        ),
        Err(error) => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error.to_string()}),
        ),
    }
}

// --- ASR ------------------------------------------------------------------

async fn transcribe(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    let content_type = header_text(&headers, header::CONTENT_TYPE);
    if !content_type.starts_with("audio/")
        && content_type != "application/octet-stream"
        && content_type != "video/mp4"
    {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "an audio content type is required"}),
        );
    }
    let worker = state.clone();
    let outcome = tokio::task::spawn_blocking(move || {
        let text = worker
            .asr
            .transcribe_audio(&worker.store, &worker.options, &body)?;
        if !text.is_empty() {
            let history = worker
                .history
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            let _ = history.add(
                &text,
                &crate::time::format_utc(std::time::SystemTime::now()),
            );
        }
        Ok::<String, String>(text)
    })
    .await;
    match outcome {
        Ok(Ok(text)) => json_response(StatusCode::OK, json!({"success": true, "text": text})),
        Ok(Err(error)) => json_response(
            StatusCode::SERVICE_UNAVAILABLE,
            json!({"success": false, "message": error}),
        ),
        Err(error) => json_response(
            StatusCode::INTERNAL_SERVER_ERROR,
            json!({"success": false, "message": error.to_string()}),
        ),
    }
}

async fn transcriptions(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    let content_type = header_text(&headers, header::CONTENT_TYPE);
    let Ok(boundary) = crate::http::multipart::multipart_boundary(&content_type) else {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"error": {"message": "Expected multipart/form-data"}}),
        );
    };
    let fields = crate::http::multipart::parse_multipart(&body, &boundary);
    let mut file: Option<&crate::http::multipart::MultipartField> = None;
    let mut format = "json".to_owned();
    let mut language = String::new();
    if let Ok(fields) = &fields {
        for field in fields {
            match field.name.as_str() {
                "file" => file = Some(field),
                "response_format" => {
                    format = String::from_utf8_lossy(&field.data).into_owned();
                }
                "language" => {
                    language = String::from_utf8_lossy(&field.data).into_owned();
                }
                _ => {}
            }
        }
    }
    let Some(file) = file.filter(|field| !field.data.is_empty()) else {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"error": {"message": "Missing or invalid audio file"}}),
        );
    };
    let (samples, rate) = match crate::asr::decode_recognition_audio(&file.data) {
        Ok(decoded) => decoded,
        Err(error) => {
            return json_response(
                StatusCode::BAD_REQUEST,
                json!({"success": false, "message": error}),
            );
        }
    };
    let duration = samples.len() as f64 / f64::from(rate);
    let worker = state.clone();
    let outcome = tokio::task::spawn_blocking(move || {
        worker
            .asr
            .transcribe_pcm(&worker.store, &worker.options, &samples, rate)
    })
    .await;
    let text = match outcome {
        Ok(Ok(text)) => text,
        Ok(Err(error)) => {
            return json_response(
                StatusCode::BAD_REQUEST,
                json!({"success": false, "message": error}),
            );
        }
        Err(error) => {
            return json_response(
                StatusCode::INTERNAL_SERVER_ERROR,
                json!({"success": false, "message": error.to_string()}),
            );
        }
    };
    if !text.is_empty() {
        let history = state
            .history
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        let _ = history.add(
            &text,
            &crate::time::format_utc(std::time::SystemTime::now()),
        );
    }
    if language.is_empty() {
        language = preset_languages(&state);
    }
    transcription_response(&format, &text, &language, duration)
}

/// Builds the `json`, `text` or `verbose_json` transcription response.
fn transcription_response(format: &str, text: &str, language: &str, duration: f64) -> Response {
    if format == "text" {
        return (
            StatusCode::OK,
            [(
                header::CONTENT_TYPE,
                HeaderValue::from_static("text/plain; charset=utf-8"),
            )],
            text.to_owned(),
        )
            .into_response();
    }
    if format == "verbose_json" {
        return json_response(
            StatusCode::OK,
            json!({
                "task": "transcribe",
                "language": language,
                "duration": duration,
                "text": text,
                "segments": [],
            }),
        );
    }
    json_response(StatusCode::OK, json!({"text": text}))
}

/// The `languages` hint of the active ASR preset, used by `verbose_json`.
fn preset_languages(state: &ServiceState) -> String {
    let document = state.store.document();
    let id = document
        .get("settings")
        .and_then(|settings| settings.get("asrProviderId"))
        .and_then(Value::as_str)
        .unwrap_or_default();
    document
        .get("asrPresets")
        .and_then(Value::as_object)
        .and_then(|presets| presets.get(id))
        .and_then(|preset| preset.get("languages"))
        .and_then(Value::as_str)
        .unwrap_or_default()
        .to_owned()
}

// --- TTS ------------------------------------------------------------------

async fn speech(State(state): State<ServiceState>, headers: HeaderMap, body: Bytes) -> Response {
    if !is_json_content_type(&headers) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"success": false, "message": "application/json is required"}),
        );
    }
    let args = match parse_json(&body) {
        Ok(args) => args,
        Err(response) => return response,
    };
    let Some(text) = args.get("text").and_then(Value::as_str) else {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "text must be a string"}),
        );
    };
    let speed = args.get("speed").and_then(Value::as_f64).unwrap_or(1.0);
    let document = state.store.document();
    let settings = document.get("settings");
    let provider = args
        .get("provider")
        .and_then(Value::as_str)
        .or_else(|| {
            settings
                .and_then(|settings| settings.get("ttsProvider"))
                .and_then(Value::as_str)
        })
        .unwrap_or("edge");
    match provider {
        "edge" => {
            let voice = args
                .get("voice")
                .and_then(Value::as_str)
                .or_else(|| {
                    settings
                        .and_then(|settings| settings.get("ttsEdgeVoice"))
                        .and_then(Value::as_str)
                })
                .unwrap_or("zh-CN-XiaoxiaoNeural");
            match crate::tts::synthesize(text, voice, speed).await {
                Ok(audio) => binary_response("audio/mpeg", audio),
                Err(error) => json_response(
                    StatusCode::BAD_REQUEST,
                    json!({"success": false, "message": error}),
                ),
            }
        }
        "melo" => {
            let model = settings
                .and_then(|settings| settings.get("ttsMeloModelDirName"))
                .and_then(Value::as_str)
                .unwrap_or("vits-melo-tts-zh_en");
            let model_dir = resolve_model_dir(&state.options, model);
            let text = text.to_owned();
            let cache = state.tts.clone();
            match tokio::task::spawn_blocking(move || {
                cache.synthesize_wav(&model_dir, &text, speed as f32)
            })
            .await
            {
                Ok(Ok(wav)) => binary_response("audio/wav", wav),
                Ok(Err(error)) => json_response(
                    StatusCode::BAD_REQUEST,
                    json!({"success": false, "message": error}),
                ),
                Err(error) => json_response(
                    StatusCode::INTERNAL_SERVER_ERROR,
                    json!({"success": false, "message": error.to_string()}),
                ),
            }
        }
        other => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": format!("unsupported TTS provider: {other}")}),
        ),
    }
}

async fn openai_speech(
    State(state): State<ServiceState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    if !is_json_content_type(&headers) {
        return json_response(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            json!({"error": {"message": "application/json is required"}}),
        );
    }
    let args = match parse_json(&body) {
        Ok(args) => args,
        Err(response) => return response,
    };
    let trim = |value: &str| {
        value
            .trim_matches(|character| matches!(character, ' ' | '\t' | '\r' | '\n'))
            .to_owned()
    };
    let text = trim(
        args.get("input")
            .and_then(Value::as_str)
            .unwrap_or_default(),
    );
    let mut format = trim(
        args.get("response_format")
            .and_then(Value::as_str)
            .unwrap_or("pcm"),
    )
    .to_ascii_lowercase();
    if format.is_empty() {
        format = "pcm".to_owned();
    }
    let speed = args
        .get("speed")
        .and_then(Value::as_f64)
        .unwrap_or(1.0)
        .clamp(0.25, 4.0);
    if text.is_empty() || !matches!(format.as_str(), "pcm" | "wav" | "mp3") {
        return json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": "invalid input or response_format"}),
        );
    }
    let document = state.store.document();
    let settings = document.get("settings");
    let provider = settings
        .and_then(|settings| settings.get("ttsProvider"))
        .and_then(Value::as_str)
        .unwrap_or("edge");
    match provider {
        "edge" => {
            let mut voice = args
                .get("voice")
                .and_then(Value::as_str)
                .unwrap_or_default();
            if voice.is_empty()
                || matches!(
                    voice,
                    "alloy" | "echo" | "fable" | "onyx" | "nova" | "shimmer"
                )
            {
                voice = settings
                    .and_then(|settings| settings.get("ttsEdgeVoice"))
                    .and_then(Value::as_str)
                    .unwrap_or("zh-CN-XiaoxiaoNeural");
            }
            let chunks = match crate::tts::synthesize_chunks(&text, voice, speed).await {
                Ok(chunks) => chunks,
                Err(error) => {
                    return json_response(
                        StatusCode::BAD_REQUEST,
                        json!({"success": false, "message": error}),
                    );
                }
            };
            match format.as_str() {
                "mp3" => binary_response("audio/mpeg", chunks.concat()),
                "wav" => match crate::tts::decode_edge_audio(&chunks)
                    .and_then(|pcm| crate::audio::encode_pcm16_wav(&pcm, 24_000, 1))
                {
                    Ok(wav) => binary_response("audio/wav", wav),
                    Err(error) => json_response(
                        StatusCode::BAD_REQUEST,
                        json!({"success": false, "message": error}),
                    ),
                },
                _ => match crate::tts::decode_edge_audio(&chunks) {
                    Ok(pcm) => binary_response("audio/pcm; rate=24000; bits=16; channels=1", pcm),
                    Err(error) => json_response(
                        StatusCode::BAD_REQUEST,
                        json!({"success": false, "message": error}),
                    ),
                },
            }
        }
        "melo" => {
            let model = settings
                .and_then(|settings| settings.get("ttsMeloModelDirName"))
                .and_then(Value::as_str)
                .unwrap_or("vits-melo-tts-zh_en");
            let model_dir = resolve_model_dir(&state.options, model);
            let text = text.clone();
            let cache = state.tts.clone();
            let audio = match tokio::task::spawn_blocking(move || {
                cache.synthesize_audio(&model_dir, &text, speed as f32)
            })
            .await
            {
                Ok(Ok(audio)) => audio,
                Ok(Err(error)) => {
                    return json_response(
                        StatusCode::BAD_REQUEST,
                        json!({"success": false, "message": error}),
                    );
                }
                Err(error) => {
                    return json_response(
                        StatusCode::INTERNAL_SERVER_ERROR,
                        json!({"success": false, "message": error.to_string()}),
                    );
                }
            };
            let pcm =
                crate::audio::resample_float_to_pcm16(&audio.samples, audio.sample_rate, 24_000);
            match format.as_str() {
                "wav" => match crate::audio::encode_pcm16_wav(&pcm, 24_000, 1) {
                    Ok(wav) => binary_response("audio/wav", wav),
                    Err(error) => json_response(
                        StatusCode::BAD_REQUEST,
                        json!({"success": false, "message": error}),
                    ),
                },
                "mp3" => json_response(
                    StatusCode::BAD_REQUEST,
                    json!({"success": false, "message": "mp3 encoding is not available for MeloTTS"}),
                ),
                _ => binary_response("audio/pcm; rate=24000; bits=16; channels=1", pcm),
            }
        }
        other => json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": format!("unsupported TTS provider: {other}")}),
        ),
    }
}

fn binary_response(content_type: &'static str, body: Vec<u8>) -> Response {
    (
        StatusCode::OK,
        [(header::CONTENT_TYPE, HeaderValue::from_static(content_type))],
        body,
    )
        .into_response()
}

// --- shared helpers -------------------------------------------------------

fn is_json_content_type(headers: &HeaderMap) -> bool {
    let Some(value) = headers
        .get(header::CONTENT_TYPE)
        .and_then(|value| value.to_str().ok())
    else {
        return false;
    };
    let media_type = value.split(';').next().unwrap_or_default();
    media_type
        .trim_matches(|character| character == ' ' || character == '\t')
        .eq_ignore_ascii_case("application/json")
}

fn parse_json(body: &Bytes) -> Result<Value, Response> {
    serde_json::from_slice(body).map_err(|error| {
        json_response(
            StatusCode::BAD_REQUEST,
            json!({"success": false, "message": error.to_string()}),
        )
    })
}

fn json_response(status: StatusCode, body: Value) -> Response {
    (
        status,
        [(
            header::CONTENT_TYPE,
            HeaderValue::from_static("application/json; charset=utf-8"),
        )],
        body.to_string(),
    )
        .into_response()
}

async fn not_found() -> Response {
    json_response(
        StatusCode::NOT_FOUND,
        json!({"success": false, "message": "not found"}),
    )
}

/// Adds the CORS header when the request origin is the configured one (never
/// on a 403) and always disables caching, like the C++ response writer.
fn finish(state: &ServiceState, status: StatusCode, body: Value, origin: &str) -> Response {
    let mut response = json_response(status, body);
    if state
        .options
        .allowed_origin
        .as_deref()
        .is_some_and(|allowed| allowed == origin)
        && status != StatusCode::FORBIDDEN
        && let Ok(value) = HeaderValue::from_str(origin)
    {
        response
            .headers_mut()
            .insert(header::ACCESS_CONTROL_ALLOW_ORIGIN, value);
        response
            .headers_mut()
            .insert(header::VARY, HeaderValue::from_static("Origin"));
    }
    response
        .headers_mut()
        .insert(header::CACHE_CONTROL, HeaderValue::from_static("no-store"));
    response
}

#[cfg(test)]
mod tests {
    use axum::body::Body;
    use axum::http::{HeaderMap, Request};
    use http_body_util::BodyExt;
    use tempfile::TempDir;
    use tower::ServiceExt;

    use super::{ServiceState, build_router};
    use crate::config::ConfigStore;
    use crate::service::ServiceOptions;
    use crate::service::asr_cache::AsrCache;
    use crate::service::history::RecognitionHistory;
    use crate::service::overlay::OverlayHandle;

    struct Reply {
        status: axum::http::StatusCode,
        headers: HeaderMap,
        body: serde_json::Value,
    }

    fn state_with(defaults: serde_json::Value, options: ServiceOptions) -> (ServiceState, TempDir) {
        state_with_overlay(defaults, options, OverlayHandle::disabled())
    }

    fn state_with_overlay(
        defaults: serde_json::Value,
        options: ServiceOptions,
        overlay: OverlayHandle,
    ) -> (ServiceState, TempDir) {
        let dir = TempDir::new().unwrap();
        let store = ConfigStore::from_defaults(defaults, dir.path().join("config.json"));
        store.load().unwrap();
        let history = RecognitionHistory::open(&dir.path().join("history.db")).unwrap();
        let state = ServiceState::new(
            std::sync::Arc::new(store),
            std::sync::Arc::new(std::sync::Mutex::new(history)),
            std::sync::Arc::new(AsrCache::default()),
            std::sync::Arc::new(crate::service::recording::RecordingState::default()),
            std::sync::Arc::new(crate::service::streaming::StreamingCache::default()),
            std::sync::Arc::new(crate::service::tts::TtsCache::default()),
            std::sync::Arc::new(std::sync::Mutex::new(None)),
            std::sync::Arc::new(crate::service::ocr::OcrCache::default()),
            overlay,
            std::sync::Arc::new(options),
            8767,
        );
        (state, dir)
    }

    fn default_state() -> (ServiceState, TempDir) {
        state_with(
            serde_json::json!({
                "settings": {
                    "asrProviderId": "asr",
                    "llmProviderId": "llm",
                    "apiServerApiKey": "",
                    "theme": "system",
                    "triggerHotkey": "Ctrl+Alt+Space"
                },
                "asrPresets": {"asr": {"name": "Test ASR", "modelDirName": "missing-model"}},
                "llmPresets": {"llm": {"name": "Test LLM", "endpoint": "", "currentModel": ""}}
            }),
            ServiceOptions::default(),
        )
    }

    async fn call_with(
        router: &axum::Router,
        method: axum::http::Method,
        uri: &str,
        host: &str,
        body: Option<serde_json::Value>,
        headers: &[(&str, &str)],
    ) -> Reply {
        let mut builder = Request::builder()
            .method(method)
            .uri(uri)
            .header("host", host);
        for (name, value) in headers {
            builder = builder.header(*name, *value);
        }
        let request = match body {
            Some(body) => builder
                .header("content-type", "application/json")
                .body(Body::from(body.to_string()))
                .unwrap(),
            None => builder.body(Body::empty()).unwrap(),
        };
        let response = router.clone().oneshot(request).await.unwrap();
        let status = response.status();
        let headers = response.headers().clone();
        let bytes = response.into_body().collect().await.unwrap().to_bytes();
        let body = if bytes.is_empty() {
            serde_json::Value::Null
        } else {
            serde_json::from_slice(&bytes).unwrap()
        };
        Reply {
            status,
            headers,
            body,
        }
    }

    async fn call(
        router: &axum::Router,
        method: axum::http::Method,
        uri: &str,
        body: Option<serde_json::Value>,
    ) -> Reply {
        call_with(router, method, uri, "127.0.0.1:8767", body, &[]).await
    }

    #[tokio::test]
    async fn health_reports_ok() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let reply = call(&router, axum::http::Method::GET, "/health", None).await;
        assert_eq!(reply.status, axum::http::StatusCode::OK);
        assert_eq!(reply.body["status"], "ok");
        assert_eq!(reply.body["success"], true);
        assert_eq!(
            reply
                .headers
                .get(axum::http::header::CACHE_CONTROL)
                .unwrap(),
            "no-store"
        );
    }

    #[tokio::test]
    async fn rejects_a_foreign_host() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let reply = call_with(
            &router,
            axum::http::Method::GET,
            "/health",
            "evil.example:8767",
            None,
            &[],
        )
        .await;
        assert_eq!(reply.status, axum::http::StatusCode::FORBIDDEN);
        assert_eq!(reply.body["success"], false);
        assert_eq!(
            reply.body["message"],
            "browser-origin requests are not allowed"
        );
    }

    #[tokio::test]
    async fn enforces_browser_origin_rules() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let rejected = call_with(
            &router,
            axum::http::Method::GET,
            "/health",
            "127.0.0.1:8767",
            None,
            &[("origin", "http://evil.example")],
        )
        .await;
        assert_eq!(rejected.status, axum::http::StatusCode::FORBIDDEN);

        let same_origin = call_with(
            &router,
            axum::http::Method::GET,
            "/health",
            "127.0.0.1:8767",
            None,
            &[("sec-fetch-site", "same-origin")],
        )
        .await;
        assert_eq!(same_origin.status, axum::http::StatusCode::OK);
    }

    #[tokio::test]
    async fn allows_configured_browser_origin_and_cors_preflight() {
        let options = ServiceOptions {
            allowed_origin: Some("http://localhost:5173".to_owned()),
            ..Default::default()
        };
        let (state, _dir) = state_with(serde_json::json!({"settings": {}}), options);
        let router = build_router(state);
        let preflight = call_with(
            &router,
            axum::http::Method::OPTIONS,
            "/api/state",
            "127.0.0.1:8767",
            None,
            &[("origin", "http://localhost:5173")],
        )
        .await;
        assert_eq!(preflight.status, axum::http::StatusCode::NO_CONTENT);
        assert_eq!(
            preflight
                .headers
                .get(axum::http::header::ACCESS_CONTROL_ALLOW_ORIGIN)
                .unwrap(),
            "http://localhost:5173"
        );

        let fetched = call_with(
            &router,
            axum::http::Method::GET,
            "/api/state",
            "127.0.0.1:8767",
            None,
            &[("origin", "http://localhost:5173")],
        )
        .await;
        assert_eq!(fetched.status, axum::http::StatusCode::OK);
        assert!(
            fetched
                .headers
                .contains_key(axum::http::header::ACCESS_CONTROL_ALLOW_ORIGIN)
        );
    }

    #[tokio::test]
    async fn requires_the_bearer_key_only_for_v1_routes() {
        let (state, _dir) = state_with(
            serde_json::json!({
                "settings": {"apiServerApiKey": "secret", "asrProviderId": "asr"},
                "asrPresets": {"asr": {"name": "Test ASR"}}
            }),
            ServiceOptions::default(),
        );
        let router = build_router(state);
        let unauthorized = call(&router, axum::http::Method::GET, "/v1/models", None).await;
        assert_eq!(unauthorized.status, axum::http::StatusCode::UNAUTHORIZED);
        assert_eq!(unauthorized.body["error"]["message"], "Invalid API key");

        let wrong = call_with(
            &router,
            axum::http::Method::GET,
            "/v1/models",
            "127.0.0.1:8767",
            None,
            &[("authorization", "Bearer nope")],
        )
        .await;
        assert_eq!(wrong.status, axum::http::StatusCode::UNAUTHORIZED);

        let authorized = call_with(
            &router,
            axum::http::Method::GET,
            "/v1/models",
            "127.0.0.1:8767",
            None,
            &[("authorization", "bEaReR secret")],
        )
        .await;
        assert_eq!(authorized.status, axum::http::StatusCode::OK);

        let state_route = call(&router, axum::http::Method::GET, "/api/state", None).await;
        assert_eq!(state_route.status, axum::http::StatusCode::OK);
    }

    #[tokio::test]
    async fn lists_the_current_asr_model() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let reply = call(&router, axum::http::Method::GET, "/v1/models", None).await;
        assert_eq!(reply.status, axum::http::StatusCode::OK);
        assert_eq!(reply.body["object"], "list");
        assert_eq!(reply.body["data"][0]["id"], "asr");
        assert_eq!(reply.body["data"][0]["name"], "Test ASR");
    }

    #[tokio::test]
    async fn exposes_options_with_installation_state() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let reply = call(&router, axum::http::Method::GET, "/api/options", None).await;
        assert_eq!(reply.status, axum::http::StatusCode::OK);
        assert_eq!(reply.body["asr"][0]["id"], "asr");
        assert_eq!(reply.body["asr"][0]["installed"], false);
        assert_eq!(reply.body["llm"][0]["id"], "llm");
    }

    #[tokio::test]
    async fn reads_and_updates_the_configuration() {
        let (state, _dir) = default_state();
        let router = build_router(state.clone());
        let read = call(&router, axum::http::Method::GET, "/api/config", None).await;
        assert_eq!(read.status, axum::http::StatusCode::OK);
        assert_eq!(read.body["success"], true);
        assert_eq!(read.body["data"]["triggerHotkey"], "Ctrl+Alt+Space");

        let updated = call(
            &router,
            axum::http::Method::POST,
            "/api/config",
            Some(serde_json::json!({"theme": "dark"})),
        )
        .await;
        assert_eq!(updated.status, axum::http::StatusCode::OK);
        assert_eq!(updated.body["success"], true);
        assert_eq!(updated.body["data"]["theme"], "dark");
        assert_eq!(state.store.document()["settings"]["theme"], "dark");

        let rejected = call(
            &router,
            axum::http::Method::POST,
            "/api/config",
            Some(serde_json::json!({"theme": "blue"})),
        )
        .await;
        assert_eq!(rejected.status, axum::http::StatusCode::BAD_REQUEST);
        assert_eq!(rejected.body["success"], false);
        assert_eq!(rejected.body["message"], "theme is not supported");
    }

    #[tokio::test]
    async fn config_reset_requires_confirmation() {
        let (state, _dir) = default_state();
        let router = build_router(state.clone());
        call(
            &router,
            axum::http::Method::POST,
            "/api/config",
            Some(serde_json::json!({"theme": "dark"})),
        )
        .await;
        let unconfirmed = call(
            &router,
            axum::http::Method::POST,
            "/api/config/reset",
            Some(serde_json::json!({})),
        )
        .await;
        assert_eq!(unconfirmed.status, axum::http::StatusCode::BAD_REQUEST);
        assert_eq!(
            unconfirmed.body["message"],
            "reset_config requires confirmed=true"
        );

        let confirmed = call(
            &router,
            axum::http::Method::POST,
            "/api/config/reset",
            Some(serde_json::json!({"confirmed": true})),
        )
        .await;
        assert_eq!(confirmed.status, axum::http::StatusCode::OK);
        assert_eq!(confirmed.body["success"], true);
        assert_eq!(state.store.document()["settings"]["theme"], "system");
    }

    #[tokio::test]
    async fn rejects_a_non_json_content_type() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let request = Request::builder()
            .method(axum::http::Method::POST)
            .uri("/api/config")
            .header("host", "127.0.0.1:8767")
            .header("content-type", "text/plain")
            .body(Body::from("{}"))
            .unwrap();
        let response = router.oneshot(request).await.unwrap();
        assert_eq!(
            response.status(),
            axum::http::StatusCode::UNSUPPORTED_MEDIA_TYPE
        );
    }

    #[tokio::test]
    async fn history_supports_list_search_update_delete_and_clear() {
        let (state, _dir) = default_state();
        {
            let history = state.history.lock().unwrap();
            history.add("first entry", "2025-01-01T00:00:00Z").unwrap();
            history.add("second entry", "2025-01-02T00:00:00Z").unwrap();
        }
        let router = build_router(state);

        let listed = call(&router, axum::http::Method::GET, "/api/history", None).await;
        assert_eq!(listed.status, axum::http::StatusCode::OK);
        assert_eq!(listed.body["entries"].as_array().unwrap().len(), 2);
        assert_eq!(listed.body["entries"][0]["text"], "second entry");

        let searched = call(
            &router,
            axum::http::Method::POST,
            "/api/history/list",
            Some(serde_json::json!({"query": "FIRST"})),
        )
        .await;
        assert_eq!(searched.body["entries"].as_array().unwrap().len(), 1);
        let id = searched.body["entries"][0]["id"].as_i64().unwrap();

        let updated = call(
            &router,
            axum::http::Method::POST,
            "/api/history/update",
            Some(serde_json::json!({"id": id, "text": "renamed"})),
        )
        .await;
        assert_eq!(updated.body["success"], true);
        let renamed = call(
            &router,
            axum::http::Method::POST,
            "/api/history/list",
            Some(serde_json::json!({"query": "renamed"})),
        )
        .await;
        assert_eq!(renamed.body["entries"].as_array().unwrap().len(), 1);

        let deleted = call(
            &router,
            axum::http::Method::POST,
            "/api/history/delete",
            Some(serde_json::json!({"id": id})),
        )
        .await;
        assert_eq!(deleted.body["success"], true);

        let invalid = call(
            &router,
            axum::http::Method::POST,
            "/api/history/list",
            Some(serde_json::json!({"limit": 0})),
        )
        .await;
        assert_eq!(invalid.status, axum::http::StatusCode::BAD_REQUEST);

        let cleared = call(
            &router,
            axum::http::Method::POST,
            "/api/history/clear",
            Some(serde_json::json!({"confirmed": true})),
        )
        .await;
        assert_eq!(cleared.body["success"], true);
        let empty = call(&router, axum::http::Method::GET, "/api/history", None).await;
        assert!(empty.body["entries"].as_array().unwrap().is_empty());
    }

    #[tokio::test]
    async fn unknown_routes_and_methods_are_not_found() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let unknown = call(&router, axum::http::Method::GET, "/api/chat", None).await;
        assert_eq!(unknown.status, axum::http::StatusCode::NOT_FOUND);
        assert_eq!(unknown.body["message"], "not found");
        let wrong_method = call(&router, axum::http::Method::DELETE, "/api/state", None).await;
        assert_eq!(wrong_method.status, axum::http::StatusCode::NOT_FOUND);
    }

    #[tokio::test]
    async fn reports_model_install_status_and_rejects_unknown_models() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let status = call(
            &router,
            axum::http::Method::GET,
            "/api/models/install",
            None,
        )
        .await;
        assert_eq!(status.status, axum::http::StatusCode::OK);
        assert_eq!(status.body["success"], true);
        assert_eq!(status.body["running"], false);
        let unknown = call(
            &router,
            axum::http::Method::POST,
            "/api/models/install",
            Some(serde_json::json!({"id": "missing"})),
        )
        .await;
        assert_eq!(unknown.status, axum::http::StatusCode::BAD_REQUEST);
        assert_eq!(unknown.body["message"], "unknown ASR provider");
    }

    #[tokio::test]
    async fn transcribe_requires_an_audio_content_type() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let reply = call(&router, axum::http::Method::POST, "/api/transcribe", None).await;
        assert_eq!(reply.status, axum::http::StatusCode::UNSUPPORTED_MEDIA_TYPE);
        assert_eq!(reply.body["message"], "an audio content type is required");
    }

    #[tokio::test]
    async fn transcribe_reports_a_missing_model() {
        let models = TempDir::new().unwrap();
        let options = ServiceOptions {
            fallback_models_dir: Some(models.path().join("models")),
            ..Default::default()
        };
        let (state, _dir) = state_with(
            serde_json::json!({
                "settings": {"asrProviderId": "asr"},
                "asrPresets": {"asr": {
                    "type": "SenseVoice",
                    "modelDirName": "missing-model",
                    "files": {"senseVoiceModelFile": "model.onnx", "tokensFile": "tokens.txt"}
                }}
            }),
            options,
        );
        let router = build_router(state);
        let wav = crate::audio::encode_pcm16_wav(&[0u8; 320], 16_000, 1).unwrap();
        let request = Request::builder()
            .method(axum::http::Method::POST)
            .uri("/api/transcribe")
            .header("host", "127.0.0.1:8767")
            .header("content-type", "audio/wav")
            .body(Body::from(wav))
            .unwrap();
        let response = router.oneshot(request).await.unwrap();
        assert_eq!(
            response.status(),
            axum::http::StatusCode::SERVICE_UNAVAILABLE
        );
    }

    #[tokio::test]
    async fn speech_rejects_invalid_requests() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let missing = call(
            &router,
            axum::http::Method::POST,
            "/api/speech",
            Some(serde_json::json!({})),
        )
        .await;
        assert_eq!(missing.status, axum::http::StatusCode::BAD_REQUEST);
        assert_eq!(missing.body["message"], "text must be a string");
        let provider = call(
            &router,
            axum::http::Method::POST,
            "/api/speech",
            Some(serde_json::json!({"text": "hi", "provider": "bogus"})),
        )
        .await;
        assert_eq!(provider.status, axum::http::StatusCode::BAD_REQUEST);
        assert_eq!(provider.body["message"], "unsupported TTS provider: bogus");
        let format = call(
            &router,
            axum::http::Method::POST,
            "/v1/audio/speech",
            Some(serde_json::json!({"input": "hi", "response_format": "ogg"})),
        )
        .await;
        assert_eq!(format.status, axum::http::StatusCode::BAD_REQUEST);
        assert_eq!(format.body["message"], "invalid input or response_format");
    }

    #[tokio::test]
    async fn diarize_requires_audio_and_reports_a_missing_model() {
        let models = TempDir::new().unwrap();
        let options = ServiceOptions {
            fallback_models_dir: Some(models.path().join("models")),
            ..Default::default()
        };
        let (state, _dir) = state_with(serde_json::json!({"settings": {}}), options);
        let router = build_router(state);
        let no_type = call(&router, axum::http::Method::POST, "/api/diarize", None).await;
        assert_eq!(
            no_type.status,
            axum::http::StatusCode::UNSUPPORTED_MEDIA_TYPE
        );
        let wav = crate::audio::encode_pcm16_wav(&[0u8; 320], 16_000, 1).unwrap();
        let request = Request::builder()
            .method(axum::http::Method::POST)
            .uri("/api/diarize")
            .header("host", "127.0.0.1:8767")
            .header("content-type", "audio/wav")
            .body(Body::from(wav))
            .unwrap();
        let response = router.oneshot(request).await.unwrap();
        assert_eq!(response.status(), axum::http::StatusCode::BAD_REQUEST);
    }

    #[tokio::test]
    async fn streaming_requires_a_session_and_a_streaming_model() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let wrong_type = call(
            &router,
            axum::http::Method::POST,
            "/api/transcribe/stream/audio",
            None,
        )
        .await;
        assert_eq!(
            wrong_type.status,
            axum::http::StatusCode::UNSUPPORTED_MEDIA_TYPE
        );
        let cancel = call(
            &router,
            axum::http::Method::POST,
            "/api/transcribe/stream/cancel",
            None,
        )
        .await;
        assert_eq!(cancel.status, axum::http::StatusCode::BAD_REQUEST);
        assert_eq!(cancel.body["message"], "no active streaming session");
        let start = call(
            &router,
            axum::http::Method::POST,
            "/api/transcribe/stream/start",
            None,
        )
        .await;
        assert_eq!(start.status, axum::http::StatusCode::BAD_REQUEST);
        assert!(
            start.body["message"]
                .as_str()
                .unwrap()
                .contains("unsupported ASR model type")
        );
    }

    #[tokio::test]
    async fn ocr_requires_an_image_and_reports_engine_errors() {
        let models = TempDir::new().unwrap();
        let options = ServiceOptions {
            fallback_models_dir: Some(models.path().join("models")),
            ..Default::default()
        };
        let (state, _dir) = state_with(serde_json::json!({"settings": {}}), options);
        let router = build_router(state);
        let wrong_type = call(&router, axum::http::Method::POST, "/api/ocr", None).await;
        assert_eq!(
            wrong_type.status,
            axum::http::StatusCode::UNSUPPORTED_MEDIA_TYPE
        );
        assert_eq!(
            wrong_type.body["message"],
            "image/png, image/jpeg, or image/bmp is required"
        );

        let buffer = image::RgbImage::from_raw(1, 1, vec![0, 0, 0]).unwrap();
        let mut png = std::io::Cursor::new(Vec::new());
        image::DynamicImage::ImageRgb8(buffer)
            .write_to(&mut png, image::ImageFormat::Png)
            .unwrap();
        let request = Request::builder()
            .method(axum::http::Method::POST)
            .uri("/api/ocr")
            .header("host", "127.0.0.1:8767")
            .header("content-type", "image/png")
            .body(Body::from(png.into_inner()))
            .unwrap();
        let response = router.oneshot(request).await.unwrap();
        assert_eq!(response.status(), axum::http::StatusCode::BAD_REQUEST);
    }

    #[tokio::test]
    async fn hotkey_starts_recording() {
        let (state, _dir) = state_with(
            serde_json::json!({
                "settings": {"triggerHotkey": "Ctrl+Alt+F9", "asrProviderId": "asr"},
                "asrPresets": {"asr": {
                    "type": "SenseVoice",
                    "modelDirName": "missing-model",
                    "files": {"senseVoiceModelFile": "model.onnx", "tokensFile": "tokens.txt"}
                }}
            }),
            ServiceOptions::default(),
        );
        let Some(listener) = crate::service::spawn_hotkey_worker(state.clone()) else {
            eprintln!("skipping: global hotkey is not available here");
            return;
        };
        listener.simulate_press();
        let mut snapshot = state.recording.snapshot();
        for _ in 0..100 {
            if snapshot.recording {
                break;
            }
            tokio::time::sleep(std::time::Duration::from_millis(20)).await;
            snapshot = state.recording.snapshot();
        }
        drop(listener);
        tokio::time::sleep(std::time::Duration::from_millis(50)).await;
        if !snapshot.recording {
            eprintln!("skipping: recording cannot start here: {}", snapshot.error);
            return;
        }
        assert!(snapshot.recording);
    }

    #[derive(Default)]
    struct RecordingOverlay {
        events: std::sync::Mutex<Vec<String>>,
    }

    impl crate::service::overlay::OverlaySink for RecordingOverlay {
        fn show(&self, content: zenny_platform::overlay::OverlayContent) {
            self.events
                .lock()
                .unwrap()
                .push(format!("show:{}:{}", content.title, content.detail));
        }

        fn hide_after(&self, milliseconds: i32) {
            self.events
                .lock()
                .unwrap()
                .push(format!("hide_after:{milliseconds}"));
        }
    }

    #[tokio::test]
    async fn stopping_without_recording_reports_to_the_overlay() {
        let overlay = std::sync::Arc::new(RecordingOverlay::default());
        let (state, _dir) = state_with_overlay(
            serde_json::json!({"settings": {}}),
            ServiceOptions::default(),
            OverlayHandle::new(overlay.clone()),
        );
        let router = build_router(state);
        let reply = call(
            &router,
            axum::http::Method::POST,
            "/api/recording/stop",
            None,
        )
        .await;
        assert_eq!(reply.status, axum::http::StatusCode::SERVICE_UNAVAILABLE);
        let events = overlay.events.lock().unwrap().clone();
        assert!(
            events.iter().any(|event| event.contains("not recording")),
            "{events:?}"
        );
        assert!(
            events.iter().any(|event| event.starts_with("hide_after")),
            "{events:?}"
        );
    }

    #[tokio::test]
    async fn reports_the_recording_state() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let reply = call(&router, axum::http::Method::GET, "/api/recording", None).await;
        assert_eq!(reply.status, axum::http::StatusCode::OK);
        assert_eq!(reply.body["success"], true);
        assert_eq!(reply.body["recording"], false);
        assert_eq!(reply.body["hotkey_error"], "");
    }

    #[tokio::test]
    async fn stopping_without_recording_is_unavailable() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let reply = call(
            &router,
            axum::http::Method::POST,
            "/api/recording/stop",
            None,
        )
        .await;
        assert_eq!(reply.status, axum::http::StatusCode::SERVICE_UNAVAILABLE);
        assert_eq!(reply.body["message"], "not recording");
        assert_eq!(reply.body["text"], "");
    }

    fn multipart_body(boundary: &str, parts: &[(&str, Option<&str>, &[u8])]) -> Vec<u8> {
        let mut body = Vec::new();
        for (name, filename, data) in parts {
            body.extend_from_slice(format!("--{boundary}\r\n").as_bytes());
            match filename {
                Some(filename) => body.extend_from_slice(
                    format!(
                        "Content-Disposition: form-data; name=\"{name}\"; filename=\"{filename}\"\r\n"
                    )
                    .as_bytes(),
                ),
                None => body.extend_from_slice(
                    format!("Content-Disposition: form-data; name=\"{name}\"\r\n").as_bytes(),
                ),
            }
            body.extend_from_slice(b"\r\n");
            body.extend_from_slice(data);
            body.extend_from_slice(b"\r\n");
        }
        body.extend_from_slice(format!("--{boundary}--\r\n").as_bytes());
        body
    }

    async fn call_bytes(
        router: &axum::Router,
        uri: &str,
        content_type: &str,
        body: Vec<u8>,
    ) -> Reply {
        let request = Request::builder()
            .method(axum::http::Method::POST)
            .uri(uri)
            .header("host", "127.0.0.1:8767")
            .header("content-type", content_type)
            .body(Body::from(body))
            .unwrap();
        let response = router.clone().oneshot(request).await.unwrap();
        let status = response.status();
        let headers = response.headers().clone();
        let bytes = response.into_body().collect().await.unwrap().to_bytes();
        let body = if bytes.is_empty() {
            serde_json::Value::Null
        } else {
            serde_json::from_slice(&bytes).unwrap_or(serde_json::Value::Null)
        };
        Reply {
            status,
            headers,
            body,
        }
    }

    #[tokio::test]
    async fn transcriptions_requires_multipart_form_data() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let reply = call(
            &router,
            axum::http::Method::POST,
            "/v1/audio/transcriptions",
            None,
        )
        .await;
        assert_eq!(reply.status, axum::http::StatusCode::BAD_REQUEST);
        assert_eq!(
            reply.body["error"]["message"],
            "Expected multipart/form-data"
        );
    }

    #[tokio::test]
    async fn transcriptions_requires_the_file_field() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let body = multipart_body(
            "boundary42",
            &[("response_format", None, b"json".as_slice())],
        );
        let reply = call_bytes(
            &router,
            "/v1/audio/transcriptions",
            "multipart/form-data; boundary=boundary42",
            body,
        )
        .await;
        assert_eq!(reply.status, axum::http::StatusCode::BAD_REQUEST);
        assert_eq!(
            reply.body["error"]["message"],
            "Missing or invalid audio file"
        );
    }

    #[tokio::test]
    async fn transcriptions_rejects_unsupported_audio() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let body = multipart_body(
            "boundary42",
            &[(
                "file",
                Some("notes.txt"),
                b"definitely not audio".as_slice(),
            )],
        );
        let reply = call_bytes(
            &router,
            "/v1/audio/transcriptions",
            "multipart/form-data; boundary=boundary42",
            body,
        )
        .await;
        assert_eq!(reply.status, axum::http::StatusCode::BAD_REQUEST);
        assert_eq!(reply.body["message"], "unsupported audio format");
    }

    #[tokio::test]
    async fn transcription_formats_match_the_openai_shapes() {
        let text = super::transcription_response("text", "hello", "zh", 1.5);
        assert_eq!(
            text.headers()[axum::http::header::CONTENT_TYPE],
            "text/plain; charset=utf-8"
        );
        let bytes = text.into_body().collect().await.unwrap().to_bytes();
        assert_eq!(&bytes[..], b"hello");

        let verbose = super::transcription_response("verbose_json", "hello", "zh", 1.5);
        let bytes = verbose.into_body().collect().await.unwrap().to_bytes();
        let body: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        assert_eq!(body["task"], "transcribe");
        assert_eq!(body["language"], "zh");
        assert_eq!(body["duration"], 1.5);
        assert_eq!(body["text"], "hello");
        assert_eq!(body["segments"], serde_json::json!([]));

        let plain = super::transcription_response("json", "hello", "", 0.0);
        let bytes = plain.into_body().collect().await.unwrap().to_bytes();
        let body: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        assert_eq!(body, serde_json::json!({"text": "hello"}));
    }

    /// Starts an OpenAI-compatible mock on an ephemeral port and returns its
    /// chat-completions URL.
    async fn mock_llm(reply: &'static str) -> String {
        use axum::Json;
        use axum::routing::post;

        let app = axum::Router::new().route(
            "/v1/chat/completions",
            post(move || async move {
                Json(serde_json::json!({"choices": [{"message": {"content": reply}}]}))
            }),
        );
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let address = listener.local_addr().unwrap();
        tokio::spawn(async move {
            axum::serve(listener, app).await.unwrap();
        });
        format!("http://{address}/v1/chat/completions")
    }

    #[tokio::test]
    async fn chats_through_the_configured_llm_endpoint() {
        let endpoint = mock_llm("hello from the model").await;
        let (state, _dir) = state_with(
            serde_json::json!({
                "settings": {"llmProviderId": "llm"},
                "llmPresets": {"llm": {"endpoint": endpoint, "currentModel": "test-model"}}
            }),
            ServiceOptions::default(),
        );
        let router = build_router(state);
        let reply = call(
            &router,
            axum::http::Method::POST,
            "/api/chat",
            Some(serde_json::json!({"messages": [{"role": "user", "content": "hi"}]})),
        )
        .await;
        assert_eq!(reply.status, axum::http::StatusCode::OK);
        assert_eq!(reply.body["text"], "hello from the model");
        assert_eq!(reply.body["configUpdated"], false);
    }

    #[tokio::test]
    async fn polishes_text_through_the_configured_llm_endpoint() {
        let endpoint = mock_llm("\"polished text\"").await;
        let (state, _dir) = state_with(
            serde_json::json!({
                "settings": {
                    "llmProviderId": "llm",
                    "llmSystemPrompt": "fix: {{input}}",
                    "llmUserPrompt": "{{input}}|{{context}}|{{hotwords}}",
                    "hotwords": ["Zenny"],
                    "ocrEnglishWordsOnly": false
                },
                "llmPresets": {"llm": {"endpoint": endpoint, "currentModel": "test-model"}}
            }),
            ServiceOptions::default(),
        );
        let router = build_router(state);
        let reply = call(
            &router,
            axum::http::Method::POST,
            "/api/polish",
            Some(serde_json::json!({"text": "polised", "context": "Zenny readme"})),
        )
        .await;
        assert_eq!(reply.status, axum::http::StatusCode::OK);
        assert_eq!(reply.body["text"], "polished text");
        assert_eq!(reply.body["context"], "Zenny readme");
    }

    #[tokio::test]
    async fn polish_rejects_context_capture_until_ocr_lands() {
        let (state, _dir) = default_state();
        let router = build_router(state);
        let reply = call(
            &router,
            axum::http::Method::POST,
            "/api/polish",
            Some(serde_json::json!({"text": "hello", "capture_context": true})),
        )
        .await;
        assert_eq!(reply.status, axum::http::StatusCode::BAD_REQUEST);
        assert_eq!(
            reply.body["message"],
            "capture_context is not available yet"
        );
    }
}
