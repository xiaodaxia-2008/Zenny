//! Audio helpers, ported from `src/core/wav_encoder.cpp`, `wav_decoder.cpp`
//! and `audio_decode.cpp` (the native part; FFmpeg stays out of the Rust build).

pub mod capture;
pub mod mp3;
pub mod pcm;
pub mod segmentation;
pub mod wav;

pub use capture::{AudioFormat, Recorder};
pub use pcm::{float_to_pcm16, mono_resample, pcm16_le, resample_float_to_pcm16};
pub use segmentation::{AudioSegment, segment_audio_by_silence};
pub use wav::{Pcm16Wav, decode_pcm16_wav, encode_pcm16_wav};
