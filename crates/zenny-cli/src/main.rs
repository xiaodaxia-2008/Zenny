//! Minimal headless CLI for the Rust workspace.
//!
//! This is intentionally small: it exercises `zenny-core` and
//! `zenny-platform` while the real CLI surface (service, models, providers)
//! is migrated. Run `zenny check <config.json>` to inspect a configuration.

use std::process::ExitCode;

use serde_json::Value;
use zenny_core::config::SettingsState;
use zenny_platform::app_data_dir;

fn main() -> ExitCode {
    let mut arguments = std::env::args().skip(1);
    match arguments.next().as_deref() {
        Some("check") => match arguments.next() {
            Some(path) => check(&path),
            None => usage(),
        },
        Some("data-dir") => {
            println!("{}", app_data_dir().display());
            ExitCode::SUCCESS
        }
        _ => usage(),
    }
}

fn check(path: &str) -> ExitCode {
    let text = match std::fs::read_to_string(path) {
        Ok(text) => text,
        Err(error) => {
            eprintln!("cannot read {path}: {error}");
            return ExitCode::FAILURE;
        }
    };
    let document: Value = match serde_json::from_str(&text) {
        Ok(document) => document,
        Err(error) => {
            eprintln!("{path} is not valid JSON: {error}");
            return ExitCode::FAILURE;
        }
    };
    let state = SettingsState::from_document(&document);
    println!("config: {path}");
    for section in ["asrPresets", "llmPresets", "ocrPresets"] {
        let count = document
            .get(section)
            .and_then(Value::as_object)
            .map_or(0, serde_json::Map::len);
        println!("  {section}: {count}");
    }
    println!(
        "  trigger hotkey: {}",
        state.trigger_hotkey.as_deref().unwrap_or("(unset)")
    );
    println!(
        "  llm provider: {}",
        state.llm_provider_id.as_deref().unwrap_or("(unset)")
    );
    println!(
        "  asr provider: {}",
        state.asr_provider_id.as_deref().unwrap_or("(unset)")
    );
    ExitCode::SUCCESS
}

fn usage() -> ExitCode {
    eprintln!("usage: zenny check <config.json>");
    eprintln!("       zenny data-dir");
    ExitCode::from(2)
}
