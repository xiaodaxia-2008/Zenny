//! Zenny core engine.
//!
//! The C++ implementation lives in `src/core` at the repository root. This
//! crate is its Rust replacement, migrated module by module so both can run
//! side by side while the existing black-box tests keep passing.

pub mod archive;
pub mod asr;
pub mod audio;
pub mod cancel;
pub mod config;
pub mod download;
pub mod http;
pub mod llm;
pub mod model_installer;
pub mod ocr;
pub mod service;
pub mod speaker;
pub mod text;
pub mod time;
pub mod tts;
pub mod wake_word;
