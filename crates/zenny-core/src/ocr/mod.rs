//! OCR helpers, ported from `src/core/ocr_*`.

pub mod artifact;
pub mod crop;
pub mod geometry;
#[cfg(feature = "ocr")]
pub mod inference;
pub mod preprocess;
pub mod recognition;
pub mod stopwords;

pub use artifact::{OcrTokenKind, looks_like_ocr_artifact, should_keep_ocr_token};
pub use geometry::{OcrDetection, OcrPoint, detect_ocr_regions};

#[cfg(all(test, feature = "ocr"))]
mod tests {
    use std::path::PathBuf;

    fn models_dir() -> PathBuf {
        zenny_platform::app_data_dir()
            .join("models")
            .join("ppocrv6_small")
    }

    /// Proves ONNX Runtime is linkable and initializable through `ort` in this
    /// workspace (API 24 matches the bundled ONNX Runtime 1.24.4).
    #[test]
    fn onnx_runtime_links() {
        let environment = ort::init().with_name("zenny-ocr").build();
        assert!(environment.is_ok(), "{:?}", environment.err());
    }

    /// Loads the installed PP-OCRv6 sessions and prints their tensor names.
    /// Run with `--features sherpa-onnx,ocr` and `ORT_LIB_LOCATION` set:
    /// `cargo test -p zenny-core --features sherpa-onnx,ocr --lib \
    ///  loads_the_ppocr_models -- --ignored --nocapture`
    #[test]
    #[ignore = "needs the ppocrv6 models and ORT_LIB_LOCATION"]
    fn loads_the_ppocr_models() {
        let environment = ort::init()
            .with_name("zenny-ocr")
            .build()
            .expect("ORT environment");
        for name in ["det.onnx", "rec.onnx"] {
            let path = models_dir().join(name);
            assert!(path.is_file(), "missing {}", path.display());
            let session = ort::session::Session::builder(&environment)
                .expect("session builder")
                .commit_from_file(&path)
                .expect("model loads");
            let inputs: Vec<(String, String)> = session
                .inputs()
                .iter()
                .map(|outlet| (outlet.name().to_owned(), format!("{:?}", outlet.dtype())))
                .collect();
            let outputs: Vec<(String, String)> = session
                .outputs()
                .iter()
                .map(|outlet| (outlet.name().to_owned(), format!("{:?}", outlet.dtype())))
                .collect();
            println!("{name} inputs={inputs:?} outputs={outputs:?}");
        }
    }
}
