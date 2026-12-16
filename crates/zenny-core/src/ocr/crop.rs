//! Text-line rectification: crops a detected quadrilateral out of the screen
//! image for the recognizer.
//!
//! The C++ code uses Leptonica to rotate and clip each region; this port maps
//! the quadrilateral bilinearly into a rectangular image.

use super::geometry::OcrPoint;
use super::preprocess::RgbImage;

/// Extracts `quad` (ordered top-left, top-right, bottom-right, bottom-left)
/// into an upright text-line image.
pub fn crop_quad(image: &RgbImage, quad: [OcrPoint; 4]) -> Result<RgbImage, String> {
    let [top_left, top_right, bottom_right, bottom_left] = quad;
    let distance = |a: OcrPoint, b: OcrPoint| ((a.x - b.x).powi(2) + (a.y - b.y).powi(2)).sqrt();
    let width = distance(top_left, top_right).max(distance(bottom_left, bottom_right));
    let height = distance(top_left, bottom_left).max(distance(top_right, bottom_right));
    let width = (width.round() as usize).max(1);
    let height = (height.round() as usize).max(1);
    if !top_left.x.is_finite()
        || !top_left.y.is_finite()
        || !top_right.x.is_finite()
        || !top_right.y.is_finite()
        || !bottom_right.x.is_finite()
        || !bottom_right.y.is_finite()
        || !bottom_left.x.is_finite()
        || !bottom_left.y.is_finite()
    {
        return Err("invalid PP-OCRv6 recognition crop".to_owned());
    }
    let mut pixels = Vec::with_capacity(width * height * 3);
    for y in 0..height {
        let v = if height > 1 {
            y as f32 / (height - 1) as f32
        } else {
            0.0
        };
        for x in 0..width {
            let u = if width > 1 {
                x as f32 / (width - 1) as f32
            } else {
                0.0
            };
            let top = lerp(top_left, top_right, u);
            let bottom = lerp(bottom_left, bottom_right, u);
            let point = lerp(top, bottom, v);
            pixels.extend_from_slice(&sample(image, point.x, point.y));
        }
    }
    RgbImage::new(width, height, pixels)
}

fn lerp(a: OcrPoint, b: OcrPoint, t: f32) -> OcrPoint {
    OcrPoint {
        x: a.x + (b.x - a.x) * t,
        y: a.y + (b.y - a.y) * t,
    }
}

/// Bilinear sample with edge clamping.
fn sample(image: &RgbImage, x: f32, y: f32) -> [u8; 3] {
    let x = x.clamp(0.0, (image.width - 1) as f32);
    let y = y.clamp(0.0, (image.height - 1) as f32);
    let left = x.floor() as usize;
    let top = y.floor() as usize;
    let right = (left + 1).min(image.width - 1);
    let bottom = (top + 1).min(image.height - 1);
    let dx = x - left as f32;
    let dy = y - top as f32;
    let pixel = |px: usize, py: usize| {
        let offset = (py * image.width + px) * 3;
        [
            f32::from(image.pixels[offset]),
            f32::from(image.pixels[offset + 1]),
            f32::from(image.pixels[offset + 2]),
        ]
    };
    let mut result = [0u8; 3];
    for (channel, value) in result.iter_mut().enumerate() {
        let top_value = pixel(left, top)[channel] * (1.0 - dx) + pixel(right, top)[channel] * dx;
        let bottom_value =
            pixel(left, bottom)[channel] * (1.0 - dx) + pixel(right, bottom)[channel] * dx;
        *value = (top_value * (1.0 - dy) + bottom_value * dy).round() as u8;
    }
    result
}

#[cfg(test)]
mod tests {
    use super::crop_quad;
    use crate::ocr::geometry::OcrPoint;
    use crate::ocr::preprocess::RgbImage;

    fn point(x: f32, y: f32) -> OcrPoint {
        OcrPoint { x, y }
    }

    #[test]
    fn extracts_an_axis_aligned_region() {
        // 4x2 image: left half red, right half blue.
        let mut pixels = Vec::new();
        for _ in 0..2 {
            for x in 0..4 {
                pixels.extend_from_slice(if x < 2 { &[255, 0, 0] } else { &[0, 0, 255] });
            }
        }
        let image = RgbImage::new(4, 2, pixels).unwrap();
        let crop = crop_quad(
            &image,
            [
                point(0.0, 0.0),
                point(1.0, 0.0),
                point(1.0, 1.0),
                point(0.0, 1.0),
            ],
        )
        .unwrap();
        assert_eq!(crop.width, 1);
        assert_eq!(crop.height, 1);
        assert_eq!(crop.pixels, vec![255, 0, 0]);
    }

    #[test]
    fn keeps_a_solid_region_solid() {
        let image = RgbImage::new(2, 2, [10, 20, 30].repeat(4)).unwrap();
        let crop = crop_quad(
            &image,
            [
                point(0.0, 0.0),
                point(1.0, 0.0),
                point(1.0, 1.0),
                point(0.0, 1.0),
            ],
        )
        .unwrap();
        assert_eq!(crop.pixels, [10, 20, 30].repeat(crop.width * crop.height));
    }

    #[test]
    fn rejects_non_finite_quads() {
        let image = RgbImage::new(1, 1, vec![0, 0, 0]).unwrap();
        let error = crop_quad(
            &image,
            [
                point(f32::NAN, 0.0),
                point(1.0, 0.0),
                point(1.0, 1.0),
                point(0.0, 1.0),
            ],
        )
        .unwrap_err();
        assert_eq!(error, "invalid PP-OCRv6 recognition crop");
    }
}
