//! OCR helpers, ported from `src/core/ocr_*`.

pub mod artifact;
pub mod crop;
pub mod geometry;
pub mod preprocess;
pub mod recognition;
pub mod stopwords;

pub use artifact::{OcrTokenKind, looks_like_ocr_artifact, should_keep_ocr_token};
pub use geometry::{OcrDetection, OcrPoint, detect_ocr_regions};

#[cfg(all(test, feature = "ocr"))]
mod tests {
    /// Proves ONNX Runtime is linkable and initializable through `ort` in this
    /// workspace (API 24 matches the bundled ONNX Runtime 1.24.4).
    #[test]
    fn onnx_runtime_links() {
        let environment = ort::init().with_name("zenny-ocr").build();
        assert!(environment.is_ok(), "{:?}", environment.err());
    }
}
