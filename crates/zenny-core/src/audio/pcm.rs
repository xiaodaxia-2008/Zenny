//! PCM conversion helpers, ported from `audio_decode.cpp`.

/// Interleaved `i16` samples to little-endian bytes.
pub fn pcm16_le(samples: &[i16]) -> Vec<u8> {
    let mut bytes = Vec::with_capacity(samples.len() * 2);
    for sample in samples {
        bytes.extend_from_slice(&sample.to_le_bytes());
    }
    bytes
}

/// Normalized `f32` samples to `i16`, clamping out-of-range values.
pub fn float_to_pcm16(samples: &[f32]) -> Vec<i16> {
    samples
        .iter()
        .map(|sample| (sample.clamp(-1.0, 1.0) * 32_767.0).round() as i16)
        .collect()
}

/// Resamples mono float samples and returns little-endian PCM16 bytes.
pub fn resample_float_to_pcm16(samples: &[f32], input_rate: i32, output_rate: i32) -> Vec<u8> {
    if samples.is_empty() || input_rate <= 0 || output_rate <= 0 {
        return Vec::new();
    }
    let resampled = mono_resample(samples, 1, input_rate as u32, output_rate as u32);
    pcm16_le(&float_to_pcm16(&resampled))
}

/// Downsamples interleaved audio to mono and resamples it with linear
/// interpolation.
pub fn mono_resample(
    interleaved: &[f32],
    channels: usize,
    input_rate: u32,
    output_rate: u32,
) -> Vec<f32> {
    if interleaved.is_empty() || channels == 0 || input_rate == 0 || output_rate == 0 {
        return Vec::new();
    }
    let mono: Vec<f32> = interleaved
        .chunks(channels)
        .map(|frame| frame.iter().sum::<f32>() / channels as f32)
        .collect();
    if input_rate == output_rate {
        return mono;
    }
    let ratio = f64::from(output_rate) / f64::from(input_rate);
    let count = (mono.len() as f64 * ratio) as usize;
    let mut output = Vec::with_capacity(count);
    for index in 0..count {
        let position = index as f64 / ratio;
        let left = position.floor() as usize;
        let fraction = (position - left as f64) as f32;
        let first = mono.get(left).copied().unwrap_or_default();
        let second = mono.get(left + 1).copied().unwrap_or(first);
        output.push(first + (second - first) * fraction);
    }
    output
}

#[cfg(test)]
mod tests {
    use super::{float_to_pcm16, mono_resample, pcm16_le};

    #[test]
    fn encodes_little_endian() {
        assert_eq!(pcm16_le(&[1, -1]), vec![1, 0, 255, 255]);
    }

    #[test]
    fn clamps_floats() {
        assert_eq!(float_to_pcm16(&[0.0, 1.5, -1.5]), vec![0, 32_767, -32_767]);
    }

    #[test]
    fn downmixes_and_resamples() {
        // Two stereo frames at 48 kHz become four mono samples at 96 kHz.
        let output = mono_resample(&[1.0, 1.0, 0.0, 0.0], 2, 48_000, 96_000);
        assert_eq!(output.len(), 4);
        assert_eq!(output[0], 1.0);
        assert_eq!(output[2], 0.0);
        assert!(output[1] < 1.0 && output[1] > 0.0);
    }
}
