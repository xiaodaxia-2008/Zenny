use std::fs;
use std::path::{Path, PathBuf};

use serde_json::{Value, json};
use tempfile::TempDir;
use zenny_core::config::{ConfigStore, LlmProviderUpdate, SettingsState};

/// The shipped defaults are the compatibility contract: the Rust model must
/// parse them unchanged.
const SHIPPED_CONFIG: &str = include_str!(concat!(
    env!("CARGO_MANIFEST_DIR"),
    "/../../resources/misc/config.json"
));

fn shipped() -> Value {
    serde_json::from_str(SHIPPED_CONFIG).expect("shipped config is valid JSON")
}

fn write_json(dir: &Path, name: &str, value: &Value) -> PathBuf {
    let path = dir.join(name);
    fs::write(&path, serde_json::to_string_pretty(value).unwrap()).expect("writes fixture");
    path
}

fn loaded_store(dir: &Path, defaults: Value) -> ConfigStore {
    let store = ConfigStore::from_defaults(defaults, dir.join("user.json"));
    store.load().expect("store loads");
    store
}

#[test]
fn shipped_config_round_trips_through_serde_json() {
    let document = shipped();
    let encoded = serde_json::to_string_pretty(&document).unwrap();
    let reparsed: Value = serde_json::from_str(&encoded).unwrap();
    assert_eq!(document, reparsed);
    assert_eq!(document["settings"]["llmProviderId"], "deepseek");
    assert!(document["llmPresets"].as_object().unwrap().len() >= 10);
    assert!(document["asrPresets"].as_object().unwrap().len() >= 3);
}

#[test]
fn settings_state_exposes_the_cpp_whitelist_only() {
    let state = SettingsState::from_document(&shipped());
    assert_eq!(state.trigger_hotkey.as_deref(), Some("Ctrl+Alt+Space"));
    assert_eq!(
        state.asr_provider_id.as_deref(),
        Some("sense-voice-zh-en-ja-ko-yue-int8-2024-07-17")
    );
    let encoded = serde_json::to_value(&state).unwrap();
    assert_eq!(encoded["pasteDelayMs"], 200);
    assert_eq!(encoded["overlayOpacity"], 0.8);
    for hidden in [
        "saveOcrScreenshot",
        "saveAsrAudio",
        "apiServerEnabled",
        "apiServerPort",
        "ttsMeloModelDirName",
        "ocrProviderId",
    ] {
        assert!(encoded.get(hidden).is_none(), "{hidden} must stay internal");
    }
}

#[test]
fn load_merges_the_user_document_over_defaults() {
    let dir = TempDir::new().unwrap();
    let defaults = json!({
        "settings": {"theme": "system", "language": "en", "pasteDelayMs": 200},
        "llmPresets": {"local": {"endpoint": "http://localhost", "currentModel": "a"}}
    });
    let user = json!({
        "settings": {"theme": "dark"},
        "llmPresets": {"local": {"currentModel": "b"}}
    });
    let store = ConfigStore::from_files(
        write_json(dir.path(), "defaults.json", &defaults),
        write_json(dir.path(), "user.json", &user),
    );
    store.load().unwrap();
    let document = store.document();
    assert_eq!(document["settings"]["theme"], "dark");
    assert_eq!(document["settings"]["language"], "en");
    assert_eq!(document["settings"]["pasteDelayMs"], 200);
    assert_eq!(
        document["llmPresets"]["local"]["endpoint"],
        "http://localhost"
    );
    assert_eq!(document["llmPresets"]["local"]["currentModel"], "b");
}

#[test]
fn load_lets_the_user_delete_a_default_with_null() {
    let dir = TempDir::new().unwrap();
    let defaults = json!({"settings": {"theme": "system", "language": "en"}});
    let user = json!({"settings": {"language": null}});
    let store = ConfigStore::from_files(
        write_json(dir.path(), "defaults.json", &defaults),
        write_json(dir.path(), "user.json", &user),
    );
    store.load().unwrap();
    let document = store.document();
    assert_eq!(document["settings"]["theme"], "system");
    assert!(document["settings"].get("language").is_none());
}

#[test]
fn load_follows_moved_llm_endpoints() {
    let dir = TempDir::new().unwrap();
    let defaults = json!({
        "llmPresets": {
            "go": {"endpoint": "https://opencode.ai/zen/go/v1/chat/completions"},
            "zen": {"endpoint": "https://opencode.ai/zen/v1/chat/completions"},
            "other": {"endpoint": "https://example.com/v1/chat/completions"}
        }
    });
    let store = loaded_store(dir.path(), defaults);
    let document = store.document();
    assert_eq!(
        document["llmPresets"]["go"]["endpoint"],
        "https://opencode.ai/inference/go/openai/v1/chat/completions"
    );
    assert_eq!(
        document["llmPresets"]["zen"]["endpoint"],
        "https://opencode.ai/inference/openai/v1/chat/completions"
    );
    assert_eq!(
        document["llmPresets"]["other"]["endpoint"],
        "https://example.com/v1/chat/completions"
    );
}

#[test]
fn load_reports_a_missing_defaults_file() {
    let dir = TempDir::new().unwrap();
    let store = ConfigStore::from_files(
        dir.path().join("missing.json"),
        dir.path().join("user.json"),
    );
    let error = store.load().unwrap_err();
    assert!(
        error.to_string().starts_with("cannot open defaults file:"),
        "unexpected error: {error}"
    );
}

#[test]
fn apply_patch_updates_settings_and_persists() {
    let dir = TempDir::new().unwrap();
    let defaults = json!({
        "settings": {"theme": "system", "asrProviderId": "asr"},
        "asrPresets": {"asr": {}},
        "llmPresets": {"llm": {}}
    });
    let user_path = dir.path().join("user.json");
    let store = ConfigStore::from_defaults(defaults, &user_path);
    store.load().unwrap();
    store
        .apply_patch(&json!({"theme": "light", "pasteDelayMs": 350}))
        .unwrap();
    assert_eq!(store.document()["settings"]["theme"], "light");
    assert_eq!(store.state().paste_delay_ms, Some(350));
    let saved: Value = serde_json::from_str(&fs::read_to_string(&user_path).unwrap()).unwrap();
    assert_eq!(saved["settings"]["theme"], "light");
    assert!(!PathBuf::from(format!("{}.tmp", user_path.display())).exists());
}

#[test]
fn apply_patch_rejects_unknown_providers() {
    let dir = TempDir::new().unwrap();
    let store = loaded_store(
        dir.path(),
        json!({"settings": {}, "asrPresets": {"asr": {}}, "llmPresets": {"llm": {}}}),
    );
    let error = store
        .apply_patch(&json!({"asrProviderId": "missing"}))
        .unwrap_err();
    assert_eq!(error.to_string(), "unknown ASR provider");
    let error = store
        .apply_patch(&json!({"llmProviderId": "missing"}))
        .unwrap_err();
    assert_eq!(error.to_string(), "unknown LLM provider");
}

#[test]
fn apply_patch_rejects_values_the_cpp_api_rejects() {
    let dir = TempDir::new().unwrap();
    let store = loaded_store(
        dir.path(),
        json!({"settings": {}, "asrPresets": {}, "llmPresets": {}}),
    );
    let cases = [
        (json!({"theme": "blue"}), "theme is not supported"),
        (json!({"language": 1}), "language must be a string"),
        (
            json!({"pasteDelayMs": 5001}),
            "pasteDelayMs must be an integer between 0 and 5000",
        ),
        (
            json!({"overlayOpacity": 0.05}),
            "overlayOpacity must be between 0.1 and 1.0",
        ),
        (
            json!({"hotwords": ["ok", "two\nlines"]}),
            "each hotword must be a single-line string of at most 256 bytes",
        ),
        (
            json!({"ttsProvider": "other"}),
            "ttsProvider must be edge or melo",
        ),
        (
            json!({"wakeWordLanguage": "fr"}),
            "wakeWordLanguage must be 'zh' or 'en'",
        ),
        (
            json!({"startMinimized": "yes"}),
            "startMinimized must be boolean",
        ),
        (
            json!({"unknown": 1}),
            "configuration field is not exposed: unknown",
        ),
        (json!({}), "update_config requires a non-empty object"),
    ];
    for (patch, expected) in cases {
        let error = store.apply_patch(&patch).unwrap_err();
        assert_eq!(error.to_string(), expected, "patch: {patch}");
    }

    let error = store
        .apply_patch(&json!({"regexReplacements": [{"pattern": "(", "replacement": ""}]}))
        .unwrap_err();
    assert!(
        error.to_string().starts_with("invalid regex '(':"),
        "unexpected error: {error}"
    );
}

#[test]
fn merge_document_combines_local_and_remote_edits() {
    let dir = TempDir::new().unwrap();
    let baseline = json!({"settings": {"theme": "system", "language": "en"}, "keep": 1});
    let remote = json!({"settings": {"theme": "system", "language": "zh"}, "keep": 1});
    let local = json!({"settings": {"theme": "dark", "language": "en"}, "keep": 1});
    let store = loaded_store(dir.path(), remote);
    let merged = store.merge_document(&baseline, &local).unwrap();
    assert_eq!(merged["settings"]["theme"], "dark");
    assert_eq!(merged["settings"]["language"], "zh");
    assert_eq!(store.document(), merged);
}

#[test]
fn merge_document_reports_conflicts() {
    let dir = TempDir::new().unwrap();
    let store = loaded_store(dir.path(), json!({"settings": {"theme": "light"}}));
    let baseline = json!({"settings": {"theme": "system"}});
    let local = json!({"settings": {"theme": "dark"}});
    let error = store.merge_document(&baseline, &local).unwrap_err();
    assert_eq!(
        error.to_string(),
        "configuration conflict at /settings/theme"
    );
}

#[test]
fn replace_document_requires_an_object() {
    let dir = TempDir::new().unwrap();
    let store = loaded_store(dir.path(), json!({"settings": {}}));
    let error = store.replace_document(json!([1, 2])).unwrap_err();
    assert_eq!(
        error.to_string(),
        "configuration document must be an object"
    );
}

#[test]
fn reset_restores_and_persists_the_defaults() {
    let dir = TempDir::new().unwrap();
    let defaults = json!({"settings": {"theme": "system"}});
    let user_path = dir.path().join("user.json");
    let store = ConfigStore::from_defaults(defaults, &user_path);
    store.load().unwrap();
    store.apply_patch(&json!({"theme": "dark"})).unwrap();
    assert_eq!(store.document()["settings"]["theme"], "dark");
    store.reset().unwrap();
    assert_eq!(store.document()["settings"]["theme"], "system");
    let saved: Value = serde_json::from_str(&fs::read_to_string(&user_path).unwrap()).unwrap();
    assert_eq!(saved["settings"]["theme"], "system");
}

#[test]
fn update_llm_provider_validates_and_writes() {
    let dir = TempDir::new().unwrap();
    let defaults = json!({
        "settings": {"llmProviderId": "local"},
        "llmPresets": {"local": {"endpoint": "", "currentModel": ""}}
    });
    let user_path = dir.path().join("user.json");
    let store = ConfigStore::from_defaults(defaults, &user_path);
    store.load().unwrap();
    store
        .update_llm_provider(&LlmProviderUpdate {
            endpoint: "https://example.com/v1/chat/completions".to_owned(),
            model: "example-model".to_owned(),
            api_key: Some("secret".to_owned()),
        })
        .unwrap();
    let provider = &store.document()["llmPresets"]["local"];
    assert_eq!(
        provider["endpoint"],
        "https://example.com/v1/chat/completions"
    );
    assert_eq!(provider["currentModel"], "example-model");
    assert_eq!(provider["apiKey"], "secret");

    let error = store
        .update_llm_provider(&LlmProviderUpdate {
            endpoint: "ftp://example.com".to_owned(),
            model: "example-model".to_owned(),
            api_key: None,
        })
        .unwrap_err();
    assert_eq!(error.to_string(), "invalid LLM provider settings");
}
