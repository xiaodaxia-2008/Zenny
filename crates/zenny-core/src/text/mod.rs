//! Text normalization and terminology extraction.
//!
//! Ported from `src/core/text_filter.cpp`: compatibility normalization,
//! OCR-text cleanup, token extractors and regex replacements used to build the
//! terminology context for LLM polishing.

pub mod extract;

pub use extract::{
    apply_regex_replacements, extract_broken_ocr_identifiers, extract_cjk_ocr_tokens,
    extract_english_words, extract_ocr_alphanumeric_words, extract_ocr_identifiers,
    extract_ocr_paths, extract_ocr_versions, extract_ocr_words, normalize_compatibility,
    normalize_ocr_text,
};
