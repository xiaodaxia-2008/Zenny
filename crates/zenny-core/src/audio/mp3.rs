//! Audio decoding through Symphonia, replacing the native decoders (and the
//! FFmpeg fallback) used by the C++ build.
//!
//! The enabled codecs are listed in `crates/zenny-core/Cargo.toml`; the probe
//! detects the container from the bytes, so callers do not need to know the
//! format.

use std::io::Cursor;

use symphonia::core::audio::SampleBuffer;
use symphonia::core::codecs::DecoderOptions;
use symphonia::core::errors::Error as SymphoniaError;
use symphonia::core::formats::FormatOptions;
use symphonia::core::io::MediaSourceStream;
use symphonia::core::meta::MetadataOptions;
use symphonia::core::probe::Hint;

/// Decodes MP3 bytes to mono 16-bit PCM at `target_rate`.
pub fn decode_mp3_to_pcm16(data: &[u8], target_rate: u32) -> Result<Vec<i16>, String> {
    decode_to_pcm16(data, target_rate)
}

/// Decodes any supported format (MP3, OGG/Vorbis, FLAC, AAC/M4A, ALAC, WAV,
/// …) to mono 16-bit PCM at `target_rate`.
pub fn decode_to_pcm16(data: &[u8], target_rate: u32) -> Result<Vec<i16>, String> {
    if data.is_empty() {
        return Err("empty audio".to_owned());
    }
    let stream = MediaSourceStream::new(Box::new(Cursor::new(data.to_vec())), Default::default());
    // No extension hint: the bytes are probed on their own.
    let hint = Hint::new();
    let probed = symphonia::default::get_probe()
        .format(
            &hint,
            stream,
            &FormatOptions::default(),
            &MetadataOptions::default(),
        )
        .map_err(|error| error.to_string())?;
    let mut format = probed.format;
    let track = format
        .default_track()
        .ok_or_else(|| "no audio track".to_owned())?;
    let track_id = track.id;
    let mut decoder = symphonia::default::get_codecs()
        .make(&track.codec_params, &DecoderOptions::default())
        .map_err(|error| error.to_string())?;
    let mut samples: Vec<f32> = Vec::new();
    let mut rate = target_rate;
    loop {
        let packet = match format.next_packet() {
            Ok(packet) => packet,
            Err(SymphoniaError::IoError(error))
                if error.kind() == std::io::ErrorKind::UnexpectedEof =>
            {
                break;
            }
            Err(error) => return Err(error.to_string()),
        };
        if packet.track_id() != track_id {
            continue;
        }
        match decoder.decode(&packet) {
            Ok(decoded) => {
                let spec = *decoded.spec();
                rate = spec.rate;
                let channels = spec.channels.count();
                let mut buffer = SampleBuffer::<f32>::new(decoded.capacity() as u64, spec);
                buffer.copy_interleaved_ref(decoded);
                for frame in buffer.samples().chunks(channels.max(1)) {
                    samples.push(frame.iter().sum::<f32>() / channels.max(1) as f32);
                }
            }
            Err(SymphoniaError::DecodeError(_)) => continue,
            Err(error) => return Err(error.to_string()),
        }
    }
    if samples.is_empty() {
        return Err("no audio decoded".to_owned());
    }
    let resampled = crate::audio::mono_resample(&samples, 1, rate, target_rate);
    Ok(crate::audio::float_to_pcm16(&resampled))
}

#[cfg(test)]
mod tests {
    use super::decode_to_pcm16;

    /// Half a second of a 440 Hz sine, 16 kHz mono, made with
    /// `ffmpeg -f lavfi -i "sine=frequency=440:duration=0.5" -ar 16000 -ac 1`.
    const FLAC: &[u8] = include_bytes!("testdata/tone.flac");
    const OGG: &[u8] = include_bytes!("testdata/tone.ogg");
    const M4A: &[u8] = include_bytes!("testdata/tone.m4a");

    #[test]
    fn decodes_lossless_flac() {
        let samples = decode_to_pcm16(FLAC, 16_000).unwrap();
        assert_eq!(samples.len(), 8_000);
        assert!(samples.iter().any(|sample| *sample != 0));
    }

    #[test]
    fn decodes_ogg_vorbis() {
        let samples = decode_to_pcm16(OGG, 16_000).unwrap();
        assert!((7_000..9_500).contains(&samples.len()), "{}", samples.len());
        assert!(samples.iter().any(|sample| *sample != 0));
    }

    #[test]
    fn decodes_aac_in_mp4() {
        let samples = decode_to_pcm16(M4A, 16_000).unwrap();
        assert!((7_000..9_500).contains(&samples.len()), "{}", samples.len());
        assert!(samples.iter().any(|sample| *sample != 0));
    }

    #[test]
    fn rejects_garbage() {
        assert!(decode_to_pcm16(b"not audio", 16_000).is_err());
    }
}
