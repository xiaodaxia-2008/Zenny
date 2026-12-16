//! OCR helpers, ported from `src/core/ocr_*`.

pub mod artifact;
pub mod geometry;
pub mod stopwords;

pub use artifact::{OcrTokenKind, looks_like_ocr_artifact, should_keep_ocr_token};
pub use geometry::{OcrDetection, OcrPoint, detect_ocr_regions};
