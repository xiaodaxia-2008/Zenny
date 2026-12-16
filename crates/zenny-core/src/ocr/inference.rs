//! ONNX OCR pipeline: detection with `det.onnx`, cropping and recognition
//! with `rec.onnx`, ported from the inference part of `src/core/ocr_service.cpp`.

use std::path::Path;

use ort::session::Session;
use ort::value::Tensor;

use super::crop::crop_quad;
use super::geometry::{OcrDetection, OcrPoint, detect_ocr_regions};
use super::preprocess::{RgbImage, decode_image, detector_input, recognizer_input};
use super::recognition::{ctc_greedy_decode, load_dictionary};

/// Square canvas fed to the detector.
const DETECTOR_SIZE: usize = 960;
/// Fixed recognition height of the PP-OCRv6 recognizer.
const RECOGNITION_HEIGHT: usize = 48;

/// Text and regions of one OCR run.
#[derive(Debug, Clone, PartialEq)]
pub struct OcrResult {
    pub text: String,
    pub regions: Vec<OcrDetection>,
}

/// Loaded PP-OCRv6 detector and recognizer.
pub struct OcrEngine {
    /// Kept alive: sessions borrow the environment.
    _environment: ort::environment::Environment,
    detector: Session,
    recognizer: Session,
    dictionary: Vec<String>,
}

impl OcrEngine {
    /// Loads `det.onnx`, `rec.onnx` and `ppocrv6_keys.txt` from `model_dir`.
    pub fn load(model_dir: &Path) -> Result<Self, String> {
        let environment = ort::init()
            .with_name("zenny-ocr")
            .build()
            .map_err(|error| error.to_string())?;
        let open = |name: &str| {
            let path = model_dir.join(name);
            if !path.is_file() {
                return Err(format!("missing OCR model file: {}", path.display()));
            }
            Session::builder(&environment)
                .and_then(|mut builder| builder.commit_from_file(&path))
                .map_err(|error| error.to_string())
        };
        let detector = open("det.onnx")?;
        let recognizer = open("rec.onnx")?;
        let dictionary = load_dictionary(&model_dir.join("ppocrv6_keys.txt"))?;
        Ok(Self {
            _environment: environment,
            detector,
            recognizer,
            dictionary,
        })
    }

    /// Runs detection and returns the text regions in image coordinates.
    pub fn detect(&mut self, image: &RgbImage) -> Result<Vec<OcrDetection>, String> {
        let input = detector_input(image, DETECTOR_SIZE, DETECTOR_SIZE)?;
        let tensor = Tensor::from_array((
            [1usize, 3, DETECTOR_SIZE, DETECTOR_SIZE],
            input.values.into_boxed_slice(),
        ))
        .map_err(|error| error.to_string())?;
        let outputs = self
            .detector
            .run(ort::inputs!["x" => tensor])
            .map_err(|error| error.to_string())?;
        let (_, data) = outputs["fetch_name_0"]
            .try_extract_tensor::<f32>()
            .map_err(|error| error.to_string())?;
        // DBNet output is a probability map; some exports leave the final
        // sigmoid out, so apply it when the values are clearly logits.
        let (minimum, maximum) = data
            .iter()
            .fold((f32::MAX, f32::MIN), |(low, high), value| {
                (low.min(*value), high.max(*value))
            });
        let probabilities: Vec<f32> = if minimum < 0.0 || maximum > 1.0 {
            data.iter()
                .map(|value| 1.0 / (1.0 + (-value).exp()))
                .collect()
        } else {
            data.to_vec()
        };
        let regions =
            detect_ocr_regions(&probabilities, DETECTOR_SIZE as i32, DETECTOR_SIZE as i32)?;
        // The canvas holds the scaled image in its top-left content rectangle;
        // map the quads back to source image coordinates.
        let scale_x = image.width as f32 / input.content_width as f32;
        let scale_y = image.height as f32 / input.content_height as f32;
        Ok(regions
            .into_iter()
            .map(|region| OcrDetection {
                quad: region.quad.map(|point| OcrPoint {
                    x: point.x * scale_x,
                    y: point.y * scale_y,
                }),
                score: region.score,
            })
            .collect())
    }

    /// Recognizes one upright text-line crop.
    pub fn recognize(&mut self, crop: &RgbImage) -> Result<String, String> {
        let input = recognizer_input(crop)?;
        let tensor = Tensor::from_array((
            [1usize, 3, RECOGNITION_HEIGHT, input.width],
            input.values.into_boxed_slice(),
        ))
        .map_err(|error| error.to_string())?;
        let outputs = self
            .recognizer
            .run(ort::inputs!["x" => tensor])
            .map_err(|error| error.to_string())?;
        let (shape, data) = outputs["fetch_name_0"]
            .try_extract_tensor::<f32>()
            .map_err(|error| error.to_string())?;
        let time = shape[1] as usize;
        let classes = shape[2] as usize;
        Ok(ctc_greedy_decode(data, time, classes, &self.dictionary))
    }

    /// Detects, crops and recognizes every region of `image`.
    pub fn recognize_image(&mut self, image: &RgbImage) -> Result<OcrResult, String> {
        let regions = self.detect(image)?;
        let mut lines = Vec::new();
        for region in &regions {
            let crop = crop_quad(image, region.quad)?;
            let text = self.recognize(&crop)?;
            if !text.trim().is_empty() {
                lines.push(text);
            }
        }
        Ok(OcrResult {
            text: lines.join("\n"),
            regions,
        })
    }
}

/// Decodes PNG/JPEG/BMP bytes and recognizes them.
pub fn recognize_encoded(engine: &mut OcrEngine, bytes: &[u8]) -> Result<OcrResult, String> {
    engine.recognize_image(&decode_image(bytes)?)
}

#[cfg(test)]
mod tests {
    use super::OcrEngine;

    #[test]
    fn rejects_a_missing_model() {
        let error = OcrEngine::load(std::path::Path::new("definitely-missing"))
            .map(|_| ())
            .unwrap_err();
        assert!(error.starts_with("missing OCR model file"));
    }

    #[test]
    #[ignore = "needs the ppocrv6 models, ORT_LIB_LOCATION and a desktop"]
    fn recognizes_a_screenshot() {
        let model_dir = zenny_platform::app_data_dir()
            .join("models")
            .join("ppocrv6_small");
        let mut engine = OcrEngine::load(&model_dir).expect("engine loads");
        let bmp =
            zenny_platform::screen_capture::capture_context_window().expect("screen capture works");
        let image = crate::ocr::preprocess::decode_image(&bmp).expect("bmp decodes");
        let result = engine.recognize_image(&image).expect("recognition runs");
        println!("text: {}", result.text);
        assert!(!result.text.trim().is_empty());
    }
}
