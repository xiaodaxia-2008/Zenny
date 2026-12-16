//! Text to speech, ported from `src/core/edge_tts.cpp` and `edge_gec.cpp`.
//!
//! Only the Edge provider is ported; the Melo provider needs the sherpa-onnx
//! TTS FFI and joins in the ASR/OCR phase.

pub mod edge;
pub mod gec;
pub mod melo;

pub use edge::{decode_edge_audio, split_text, synthesize, synthesize_chunks, synthesize_pcm};
pub use gec::sec_ms_gec;
pub use melo::{MeloTts, TtsAudio};
