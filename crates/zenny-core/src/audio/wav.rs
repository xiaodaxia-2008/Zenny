//! PCM16 WAV encoding and decoding, ported from `wav_encoder.cpp` and
//! `wav_decoder.cpp`.

/// A decoded 16-bit PCM WAV payload borrowed from the input bytes.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Pcm16Wav<'a> {
    pub sample_rate: u32,
    pub channels: u16,
    pub data: &'a [u8],
}

/// Wraps interleaved little-endian 16-bit PCM in a RIFF/WAVE container.
pub fn encode_pcm16_wav(pcm: &[u8], sample_rate: i32, channels: i32) -> Result<Vec<u8>, String> {
    if sample_rate <= 0 || channels <= 0 || channels > 32767 {
        return Err("Invalid PCM sample rate or channel count".to_owned());
    }
    let block_align = u32::try_from(channels).expect("checked positive") * 2;
    let byte_rate =
        u64::from(u32::try_from(sample_rate).expect("checked positive")) * u64::from(block_align);
    if byte_rate > u64::from(u32::MAX)
        || pcm.is_empty()
        || pcm.len() as u64 > u64::from(u32::MAX) - 36
        || !(pcm.len() as u32).is_multiple_of(block_align)
    {
        return Err("Invalid PCM length or byte rate for WAV".to_owned());
    }
    let pcm_size = pcm.len() as u32;
    let mut wav = Vec::with_capacity(44 + pcm.len());
    let put16 = |wav: &mut Vec<u8>, value: u16| {
        wav.extend_from_slice(&value.to_le_bytes());
    };
    let put32 = |wav: &mut Vec<u8>, value: u32| {
        wav.extend_from_slice(&value.to_le_bytes());
    };
    wav.extend_from_slice(b"RIFF");
    put32(&mut wav, 36 + pcm_size);
    wav.extend_from_slice(b"WAVE");
    wav.extend_from_slice(b"fmt ");
    put32(&mut wav, 16);
    put16(&mut wav, 1);
    put16(&mut wav, u16::try_from(channels).expect("checked range"));
    put32(&mut wav, sample_rate as u32);
    put32(&mut wav, byte_rate as u32);
    put16(&mut wav, block_align as u16);
    put16(&mut wav, 16);
    wav.extend_from_slice(b"data");
    put32(&mut wav, pcm_size);
    wav.extend_from_slice(pcm);
    Ok(wav)
}

/// Parses a 16-bit PCM RIFF/WAVE payload.
pub fn decode_pcm16_wav(input: &[u8]) -> Result<Pcm16Wav<'_>, String> {
    if input.len() < 12 || &input[0..4] != b"RIFF" || &input[8..12] != b"WAVE" {
        return Err("Not a RIFF/WAVE file".to_owned());
    }
    let riff_size = read32(&input[4..8]);
    if riff_size < 4 || u64::from(riff_size) + 8 > input.len() as u64 {
        return Err("Truncated WAV container".to_owned());
    }
    let input = &input[..riff_size as usize + 8];
    let mut sample_rate = 0u32;
    let mut channels = 0u16;
    let mut format_found = false;
    let mut pcm: &[u8] = &[];
    let mut offset = 12;
    while offset < input.len() {
        if input.len() - offset < 8 {
            return Err("Truncated WAV chunk header".to_owned());
        }
        let header = &input[offset..offset + 8];
        let size = read32(&input[offset + 4..offset + 8]) as usize;
        offset += 8;
        if size > input.len() - offset || (size & 1) > input.len() - offset - size {
            return Err("Truncated WAV chunk".to_owned());
        }
        if &header[0..4] == b"fmt " {
            if size < 16
                || read16(&input[offset..offset + 2]) != 1
                || read16(&input[offset + 14..offset + 16]) != 16
            {
                return Err("WAV must contain 16-bit PCM".to_owned());
            }
            let format = &input[offset..];
            let rate = read32(&format[4..8]);
            channels = read16(&format[2..4]);
            if channels == 0
                || rate == 0
                || rate > i32::MAX as u32
                || read16(&format[12..14]) != channels * 2
            {
                return Err("Invalid WAV format".to_owned());
            }
            sample_rate = rate;
            format_found = true;
        } else if &header[0..4] == b"data" && pcm.is_empty() {
            pcm = &input[offset..offset + size];
        }
        offset += size + (size & 1);
    }
    if !format_found || pcm.is_empty() || !pcm.len().is_multiple_of(channels as usize * 2) {
        return Err("Missing or invalid WAV PCM data".to_owned());
    }
    Ok(Pcm16Wav {
        sample_rate,
        channels,
        data: pcm,
    })
}

fn read16(bytes: &[u8]) -> u16 {
    u16::from(bytes[0]) | (u16::from(bytes[1]) << 8)
}

fn read32(bytes: &[u8]) -> u32 {
    u32::from(bytes[0])
        | (u32::from(bytes[1]) << 8)
        | (u32::from(bytes[2]) << 16)
        | (u32::from(bytes[3]) << 24)
}

#[cfg(test)]
mod tests {
    use super::{decode_pcm16_wav, encode_pcm16_wav};

    #[test]
    fn round_trips_pcm16() {
        let pcm: Vec<u8> = (0..480)
            .flat_map(|index| ((index * 100) as i16).to_le_bytes())
            .collect();
        let wav = encode_pcm16_wav(&pcm, 24_000, 1).unwrap();
        assert_eq!(&wav[0..4], b"RIFF");
        let decoded = decode_pcm16_wav(&wav).unwrap();
        assert_eq!(decoded.sample_rate, 24_000);
        assert_eq!(decoded.channels, 1);
        assert_eq!(decoded.data, pcm.as_slice());
    }

    #[test]
    fn rejects_invalid_pcm() {
        assert_eq!(
            encode_pcm16_wav(&[], 24_000, 1).unwrap_err(),
            "Invalid PCM length or byte rate for WAV"
        );
        assert_eq!(
            encode_pcm16_wav(&[0, 1, 2], 24_000, 1).unwrap_err(),
            "Invalid PCM length or byte rate for WAV"
        );
        assert_eq!(
            encode_pcm16_wav(&[0, 1], 0, 1).unwrap_err(),
            "Invalid PCM sample rate or channel count"
        );
        assert_eq!(
            decode_pcm16_wav(b"not a wav file").unwrap_err(),
            "Not a RIFF/WAVE file"
        );
    }
}
