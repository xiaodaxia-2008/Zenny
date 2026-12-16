//! Zenny core engine.
//!
//! The C++ implementation lives in `src/core` at the repository root. This
//! crate is its Rust replacement, migrated module by module so both can run
//! side by side while the existing black-box tests keep passing.

pub mod config;
pub mod llm;
pub mod service;
pub mod text;
pub mod time;
