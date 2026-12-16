//! OCR engine shared by the HTTP workers.
//!
//! Mirrors the C++ `OcrModelCache`: the model is loaded on first use and kept
//! while the directory does not change, and requests are serialized.

use std::path::Path;

use serde_json::Value;

use crate::ocr::preprocess::{RgbImage, decode_image};

/// Recognized text and region boxes (image coordinates).
#[derive(Debug, Clone, PartialEq)]
pub struct OcrOutcome {
    pub text: String,
    pub regions: Vec<Value>,
}

/// Shared OCR engine, empty until the first request.
#[derive(Default)]
pub struct OcrCache {
    #[cfg(feature = "ocr")]
    engine: std::sync::Mutex<Option<(std::path::PathBuf, crate::ocr::inference::OcrEngine)>>,
}

impl OcrCache {
    /// Recognizes `image`, loading the model from `model_dir` when needed.
    pub fn recognize(&self, model_dir: &Path, image: &RgbImage) -> Result<OcrOutcome, String> {
        #[cfg(feature = "ocr")]
        {
            let mut engine = self
                .engine
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            if engine.as_ref().is_none_or(|(path, _)| path != model_dir) {
                *engine = Some((
                    model_dir.to_path_buf(),
                    crate::ocr::inference::OcrEngine::load(model_dir)?,
                ));
            }
            let result = engine
                .as_mut()
                .expect("loaded above")
                .1
                .recognize_image(image)?;
            let regions = result
                .regions
                .iter()
                .map(|region| {
                    let xs = region.quad.iter().map(|point| point.x);
                    let ys = region.quad.iter().map(|point| point.y);
                    let min_x = xs.clone().fold(f32::MAX, f32::min);
                    let min_y = ys.clone().fold(f32::MAX, f32::min);
                    let max_x = xs.fold(f32::MIN, f32::max);
                    let max_y = ys.fold(f32::MIN, f32::max);
                    serde_json::json!({
                        "x": min_x as i32,
                        "y": min_y as i32,
                        "width": (max_x - min_x) as i32,
                        "height": (max_y - min_y) as i32,
                        "score": region.score,
                    })
                })
                .collect();
            Ok(OcrOutcome {
                text: result.text,
                regions,
            })
        }
        #[cfg(not(feature = "ocr"))]
        {
            let _ = (model_dir, image);
            Err("OCR support is not built in this binary".to_owned())
        }
    }
}

/// Decodes a PNG/JPEG/BMP request body.
pub fn decode_request_image(body: &[u8]) -> Result<RgbImage, String> {
    decode_image(body)
}

#[cfg(test)]
mod tests {
    use super::{OcrCache, decode_request_image};
    use crate::ocr::preprocess::RgbImage;

    #[test]
    fn decodes_request_images() {
        let image = RgbImage::new(2, 1, vec![1, 2, 3, 4, 5, 6]).unwrap();
        let buffer = image::RgbImage::from_raw(2, 1, image.pixels.clone()).unwrap();
        let mut png = std::io::Cursor::new(Vec::new());
        image::DynamicImage::ImageRgb8(buffer)
            .write_to(&mut png, image::ImageFormat::Png)
            .unwrap();
        assert_eq!(decode_request_image(png.get_ref()).unwrap(), image);
        assert!(decode_request_image(b"not an image").is_err());
    }

    #[test]
    fn reports_when_ocr_is_not_built() {
        let cache = OcrCache::default();
        let image = RgbImage::new(1, 1, vec![0, 0, 0]).unwrap();
        let result = cache.recognize(std::path::Path::new("models"), &image);
        if cfg!(feature = "ocr") {
            assert!(result.is_err(), "missing model dir must fail");
        } else {
            assert_eq!(
                result.unwrap_err(),
                "OCR support is not built in this binary"
            );
        }
    }
}
