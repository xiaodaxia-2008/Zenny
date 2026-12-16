//! Image decoding and OCR preprocessing, ported from `src/core/ocr_service.cpp`.
//!
//! Leptonica is replaced by the `image` crate; the tensor layout matches the
//! C++ code: NCHW with the channel planes in BGR order, normalized as
//! `channel / 127.5 - 1`, and unused space padded with -1.

use image::GenericImageView;

/// Row-major RGB image used by the OCR pipeline.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RgbImage {
    pub width: usize,
    pub height: usize,
    pub pixels: Vec<u8>,
}

impl RgbImage {
    pub fn new(width: usize, height: usize, pixels: Vec<u8>) -> Result<Self, String> {
        if width == 0 || height == 0 || pixels.len() != width * height * 3 {
            return Err("invalid RGB image".to_owned());
        }
        Ok(Self {
            width,
            height,
            pixels,
        })
    }

    fn pixel(&self, x: usize, y: usize) -> [u8; 3] {
        let offset = (y * self.width + x) * 3;
        [
            self.pixels[offset],
            self.pixels[offset + 1],
            self.pixels[offset + 2],
        ]
    }
}

/// Decodes PNG, JPEG or BMP bytes to RGB.
pub fn decode_image(bytes: &[u8]) -> Result<RgbImage, String> {
    let decoded = image::load_from_memory(bytes).map_err(|error| error.to_string())?;
    let (width, height) = decoded.dimensions();
    let rgb = decoded.to_rgb8();
    RgbImage::new(width as usize, height as usize, rgb.into_raw())
}

/// Bilinear resize to `width x height`.
fn resize(source: &RgbImage, width: usize, height: usize) -> Result<RgbImage, String> {
    let buffer = image::RgbImage::from_raw(
        source.width as u32,
        source.height as u32,
        source.pixels.clone(),
    )
    .ok_or_else(|| "invalid RGB image".to_owned())?;
    let resized = image::imageops::resize(
        &buffer,
        width as u32,
        height as u32,
        image::imageops::FilterType::Triangle,
    );
    let (width, height) = resized.dimensions();
    RgbImage::new(width as usize, height as usize, resized.into_raw())
}

/// Builds the normalized NCHW tensor for a `content_width x content_height`
/// image placed at the top left of a `width x height` canvas.
pub fn scaled_tensor(
    source: &RgbImage,
    content_width: usize,
    content_height: usize,
    width: usize,
    height: usize,
) -> Result<Vec<f32>, String> {
    if content_width == 0 || content_height == 0 || content_width > width || content_height > height
    {
        return Err("failed to resize OCR image".to_owned());
    }
    let scaled = resize(source, content_width, content_height)?;
    let plane = width * height;
    let mut values = vec![-1.0f32; plane * 3];
    for y in 0..content_height {
        for x in 0..content_width {
            let [red, green, blue] = scaled.pixel(x, y);
            let offset = y * width + x;
            values[offset] = f32::from(blue) / 127.5 - 1.0;
            values[plane + offset] = f32::from(green) / 127.5 - 1.0;
            values[2 * plane + offset] = f32::from(red) / 127.5 - 1.0;
        }
    }
    Ok(values)
}

/// Detection tensor plus the content rectangle it occupies.
#[derive(Debug, Clone, PartialEq)]
pub struct DetectorInput {
    pub values: Vec<f32>,
    pub content_width: usize,
    pub content_height: usize,
}

/// Scales the image into `width x height` keeping the aspect ratio.
pub fn detector_input(
    image: &RgbImage,
    height: usize,
    width: usize,
) -> Result<DetectorInput, String> {
    let scale = (width as f64 / image.width as f64).min(height as f64 / image.height as f64);
    let content_width = ((image.width as f64 * scale).round() as usize).clamp(1, width);
    let content_height = ((image.height as f64 * scale).round() as usize).clamp(1, height);
    Ok(DetectorInput {
        values: scaled_tensor(image, content_width, content_height, width, height)?,
        content_width,
        content_height,
    })
}

/// Recognition tensor (height 48) and its width.
#[derive(Debug, Clone, PartialEq)]
pub struct RecognitionInput {
    pub values: Vec<f32>,
    pub width: usize,
}

/// Resizes a text-line crop to height 48 and a width rounded up to a multiple
/// of 4, capped at 1600.
pub fn recognizer_input(image: &RgbImage) -> Result<RecognitionInput, String> {
    const HEIGHT: usize = 48;
    const MAX_WIDTH: usize = 1600;
    if image.width == 0 || image.height == 0 {
        return Err("invalid PP-OCRv6 recognition crop".to_owned());
    }
    let width = ((image.width as f64 * HEIGHT as f64 / image.height as f64).ceil() as usize)
        .clamp(1, MAX_WIDTH);
    let width = MAX_WIDTH.min(width.div_ceil(4) * 4);
    Ok(RecognitionInput {
        values: scaled_tensor(image, width, HEIGHT, width, HEIGHT)?,
        width,
    })
}

#[cfg(test)]
mod tests {
    use super::{RgbImage, decode_image, detector_input, recognizer_input, scaled_tensor};

    fn solid(width: usize, height: usize, color: [u8; 3]) -> RgbImage {
        RgbImage::new(width, height, color.repeat(width * height)).unwrap()
    }

    #[test]
    fn decodes_an_encoded_png() {
        let source = solid(3, 2, [10, 20, 30]);
        let buffer = image::RgbImage::from_raw(3, 2, source.pixels.clone()).unwrap();
        let mut png = std::io::Cursor::new(Vec::new());
        image::DynamicImage::ImageRgb8(buffer)
            .write_to(&mut png, image::ImageFormat::Png)
            .unwrap();
        assert_eq!(decode_image(png.get_ref()).unwrap(), source);
        assert!(decode_image(b"not an image").is_err());
    }

    #[test]
    fn builds_a_bgr_plane_tensor() {
        let red = solid(1, 1, [255, 0, 0]);
        let values = scaled_tensor(&red, 1, 1, 2, 2).unwrap();
        let plane = 4;
        // Padded pixels stay -1.
        assert_eq!(values[1], -1.0);
        assert_eq!(values[plane], -1.0);
        assert_eq!(values[2 * plane], 1.0);
        assert_eq!(values[0], -1.0);
        assert_eq!(values.len(), plane * 3);
    }

    #[test]
    fn keeps_the_detection_aspect_ratio() {
        let image = solid(100, 50, [0, 0, 0]);
        let input = detector_input(&image, 64, 64).unwrap();
        assert_eq!(input.content_width, 64);
        assert_eq!(input.content_height, 32);
        assert_eq!(input.values.len(), 64 * 64 * 3);
    }

    #[test]
    fn rounds_the_recognition_width_to_a_multiple_of_four() {
        let image = solid(100, 50, [0, 0, 0]);
        let input = recognizer_input(&image).unwrap();
        assert_eq!(input.width, 96);
        assert_eq!(input.values.len(), 96 * 48 * 3);
    }
}
