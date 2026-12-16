//! Speaker embedding and diarization, ported from `speaker_embedding.cpp`.
//!
//! The embedding extractor is reached through the C shim. Diarization uses the
//! silence-based segmentation fallback; the Silero VAD path joins once the VAD
//! model is installed. The clustering itself is plain Rust and unit tested
//! with synthetic embeddings.

use std::path::Path;

/// One diarized span.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct SpeakerSegment {
    pub start_ms: i32,
    pub end_ms: i32,
    pub speaker_id: i32,
}

/// A speech span together with its speaker embedding.
#[derive(Debug, Clone, PartialEq)]
pub struct EmbeddedSegment {
    pub start: usize,
    pub count: usize,
    pub embedding: Vec<f32>,
}

/// Cosine similarity, 0 for mismatched or empty vectors.
pub fn similarity(a: &[f32], b: &[f32]) -> f32 {
    if a.len() != b.len() || a.is_empty() {
        return 0.0;
    }
    let mut dot = 0.0f32;
    let mut norm_a = 0.0f32;
    let mut norm_b = 0.0f32;
    for (x, y) in a.iter().zip(b) {
        dot += x * y;
        norm_a += x * x;
        norm_b += y * y;
    }
    if norm_a <= 1e-12 || norm_b <= 1e-12 {
        return 0.0;
    }
    dot / (norm_a.sqrt() * norm_b.sqrt())
}

/// Greedily assigns speakers to embedded segments, updating each cluster's
/// running-mean centroid, then merges adjacent same-speaker spans.
pub fn cluster_segments(
    segments: &[EmbeddedSegment],
    sample_rate: i32,
    similarity_threshold: f32,
) -> Vec<SpeakerSegment> {
    struct Cluster {
        id: i32,
        centroid: Vec<f32>,
        count: i32,
    }
    let mut clusters: Vec<Cluster> = Vec::new();
    let mut result = Vec::new();
    for segment in segments {
        let mut best_id = -1i32;
        let mut best_similarity = -1.0f32;
        for cluster in &clusters {
            let value = similarity(&segment.embedding, &cluster.centroid);
            if value > best_similarity {
                best_similarity = value;
                best_id = cluster.id;
            }
        }
        if best_similarity >= similarity_threshold && best_id >= 0 {
            let cluster = &mut clusters[(best_id - 1) as usize];
            for (dimension, value) in segment.embedding.iter().enumerate() {
                cluster.centroid[dimension] = (cluster.centroid[dimension] * cluster.count as f32
                    + value)
                    / (cluster.count + 1) as f32;
            }
            cluster.count += 1;
        } else {
            let new_id = clusters.len() as i32 + 1;
            clusters.push(Cluster {
                id: new_id,
                centroid: segment.embedding.clone(),
                count: 1,
            });
            best_id = new_id;
        }
        result.push(SpeakerSegment {
            start_ms: (segment.start as i64 * 1000 / sample_rate as i64) as i32,
            end_ms: ((segment.start + segment.count) as i64 * 1000 / sample_rate as i64) as i32,
            speaker_id: best_id,
        });
    }
    merge_segments(&result)
}

/// Merges consecutive spans of the same speaker separated by at most 1.5 s.
pub fn merge_segments(segments: &[SpeakerSegment]) -> Vec<SpeakerSegment> {
    let mut merged: Vec<SpeakerSegment> = Vec::new();
    if let Some(first) = segments.first() {
        merged.push(*first);
    }
    for current in segments.iter().skip(1) {
        let last = merged.last_mut().expect("non-empty");
        if last.speaker_id == current.speaker_id && current.start_ms - last.end_ms <= 1500 {
            last.end_ms = current.end_ms;
        } else {
            merged.push(*current);
        }
    }
    merged
}

/// A loaded speaker-embedding extractor plus its enrollment manager.
pub struct SpeakerEmbedding {
    #[cfg(sherpa_onnx)]
    extractor: Extractor,
    #[cfg(sherpa_onnx)]
    manager: Manager,
    dimension: i32,
}

impl std::fmt::Debug for SpeakerEmbedding {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        formatter
            .debug_struct("SpeakerEmbedding")
            .field("dimension", &self.dimension)
            .finish()
    }
}

#[cfg(sherpa_onnx)]
struct Extractor(*mut std::ffi::c_void);

#[cfg(sherpa_onnx)]
unsafe impl Send for Extractor {}

#[cfg(sherpa_onnx)]
impl Drop for Extractor {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { shim::zenny_speaker_destroy(self.0) };
        }
    }
}

#[cfg(sherpa_onnx)]
struct Manager(*mut std::ffi::c_void);

#[cfg(sherpa_onnx)]
unsafe impl Send for Manager {}

#[cfg(sherpa_onnx)]
impl Drop for Manager {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { shim::zenny_speaker_manager_destroy(self.0) };
        }
    }
}

#[cfg(sherpa_onnx)]
mod shim {
    use std::ffi::{c_char, c_float, c_int, c_void};

    unsafe extern "C" {
        pub fn zenny_speaker_create(model: *const c_char, threads: c_int) -> *mut c_void;
        pub fn zenny_speaker_destroy(extractor: *mut c_void);
        pub fn zenny_speaker_dim(extractor: *mut c_void) -> c_int;
        pub fn zenny_speaker_extract(
            extractor: *mut c_void,
            samples: *const c_float,
            count: c_int,
            sample_rate: c_int,
            out: *mut c_float,
            out_size: c_int,
        ) -> c_int;
        pub fn zenny_speaker_manager_create(dimension: c_int) -> *mut c_void;
        pub fn zenny_speaker_manager_destroy(manager: *mut c_void);
        pub fn zenny_speaker_manager_add(
            manager: *mut c_void,
            name: *const c_char,
            embedding: *const c_float,
        ) -> c_int;
        pub fn zenny_speaker_manager_search(
            manager: *mut c_void,
            embedding: *const c_float,
            threshold: c_float,
            out: *mut c_char,
            out_size: c_int,
        ) -> c_int;
    }
}

impl SpeakerEmbedding {
    /// Loads the embedding model, e.g. `3dspeaker_speech_campplus_sv_zh-cn_16k-common.onnx`.
    pub fn create(model_path: &Path, num_threads: i32) -> Result<Self, String> {
        #[cfg(sherpa_onnx)]
        {
            if !model_path.is_file() {
                return Err("Speaker embedding model not found".to_owned());
            }
            let model = std::ffi::CString::new(model_path.to_string_lossy().as_bytes())
                .map_err(|_| "invalid speaker model path".to_owned())?;
            let extractor =
                unsafe { shim::zenny_speaker_create(model.as_ptr(), num_threads.max(1)) };
            if extractor.is_null() {
                return Err("Failed to create speaker embedding extractor".to_owned());
            }
            let extractor = Extractor(extractor);
            let dimension = unsafe { shim::zenny_speaker_dim(extractor.0) };
            let manager = unsafe { shim::zenny_speaker_manager_create(dimension) };
            if manager.is_null() {
                return Err("Failed to create speaker embedding manager".to_owned());
            }
            Ok(Self {
                extractor,
                manager: Manager(manager),
                dimension,
            })
        }
        #[cfg(not(sherpa_onnx))]
        {
            let _ = (model_path, num_threads);
            Err("sherpa-onnx support is not linked in this build".to_owned())
        }
    }

    pub fn dimension(&self) -> i32 {
        self.dimension
    }

    /// Speaker embedding for mono float samples, or empty on failure.
    pub fn extract(&self, samples: &[f32], sample_rate: i32) -> Vec<f32> {
        #[cfg(sherpa_onnx)]
        {
            if samples.is_empty() || sample_rate <= 0 || samples.len() > i32::MAX as usize {
                return Vec::new();
            }
            let mut embedding = vec![0.0f32; self.dimension.max(0) as usize];
            let written = unsafe {
                shim::zenny_speaker_extract(
                    self.extractor.0,
                    samples.as_ptr(),
                    samples.len() as i32,
                    sample_rate,
                    embedding.as_mut_ptr(),
                    embedding.len() as i32,
                )
            };
            embedding.truncate(written.max(0) as usize);
            embedding
        }
        #[cfg(not(sherpa_onnx))]
        {
            let _ = (samples, sample_rate);
            Vec::new()
        }
    }

    /// Enrolls a named speaker.
    pub fn add(&self, name: &str, embedding: &[f32]) -> bool {
        #[cfg(sherpa_onnx)]
        {
            if name.is_empty() || embedding.len() != self.dimension.max(0) as usize {
                return false;
            }
            let Ok(name) = std::ffi::CString::new(name) else {
                return false;
            };
            unsafe {
                shim::zenny_speaker_manager_add(self.manager.0, name.as_ptr(), embedding.as_ptr())
                    != 0
            }
        }
        #[cfg(not(sherpa_onnx))]
        {
            let _ = (name, embedding);
            false
        }
    }

    /// Finds an enrolled speaker above `threshold`.
    pub fn find(&self, embedding: &[f32], threshold: f32) -> Option<String> {
        #[cfg(sherpa_onnx)]
        {
            if embedding.len() != self.dimension.max(0) as usize {
                return None;
            }
            let mut name = vec![0 as std::ffi::c_char; 256];
            let found = unsafe {
                shim::zenny_speaker_manager_search(
                    self.manager.0,
                    embedding.as_ptr(),
                    threshold,
                    name.as_mut_ptr(),
                    name.len() as i32,
                )
            };
            if found == 0 {
                return None;
            }
            let name = unsafe { std::ffi::CStr::from_ptr(name.as_ptr()) };
            Some(name.to_string_lossy().into_owned())
        }
        #[cfg(not(sherpa_onnx))]
        {
            let _ = (embedding, threshold);
            None
        }
    }

    /// Diarizes mono float samples, splitting on silences (VAD joins with the
    /// VAD model installation).
    pub fn diarize(
        &self,
        samples: &[f32],
        sample_rate: i32,
        similarity_threshold: f32,
    ) -> Vec<SpeakerSegment> {
        if samples.is_empty() || sample_rate <= 0 || samples.len() > i32::MAX as usize {
            return Vec::new();
        }
        let mut embedded = Vec::new();
        for segment in
            crate::audio::segment_audio_by_silence(samples, sample_rate, 8, 30, 300, 0.02)
        {
            if segment.sample_count < sample_rate as usize * 2 / 5 {
                // Skip segments shorter than 400 ms.
                continue;
            }
            let embedding = self.extract(
                &samples[segment.start_sample..segment.start_sample + segment.sample_count],
                sample_rate,
            );
            if embedding.is_empty() {
                continue;
            }
            embedded.push(EmbeddedSegment {
                start: segment.start_sample,
                count: segment.sample_count,
                embedding,
            });
        }
        if embedded.is_empty() {
            return Vec::new();
        }
        cluster_segments(&embedded, sample_rate, similarity_threshold)
    }
}

#[cfg(test)]
mod tests {
    use super::{
        EmbeddedSegment, SpeakerEmbedding, SpeakerSegment, cluster_segments, merge_segments,
        similarity,
    };

    #[test]
    fn similarity_is_cosine() {
        assert!((similarity(&[1.0, 0.0], &[1.0, 0.0]) - 1.0).abs() < 1e-6);
        assert_eq!(similarity(&[1.0, 0.0], &[0.0, 1.0]), 0.0);
        assert_eq!(similarity(&[1.0], &[1.0, 0.0]), 0.0);
        assert_eq!(similarity(&[], &[]), 0.0);
        assert_eq!(similarity(&[0.0, 0.0], &[1.0, 0.0]), 0.0);
    }

    #[test]
    fn clusters_similar_embeddings_into_one_speaker() {
        let segments = vec![
            EmbeddedSegment {
                start: 0,
                count: 16_000,
                embedding: vec![1.0, 0.0, 0.0],
            },
            EmbeddedSegment {
                start: 16_000,
                count: 16_000,
                embedding: vec![0.0, 1.0, 0.0],
            },
            EmbeddedSegment {
                start: 32_000,
                count: 16_000,
                embedding: vec![0.99, 0.01, 0.0],
            },
        ];
        let result = cluster_segments(&segments, 16_000, 0.55);
        assert_eq!(result.len(), 3);
        assert_eq!(result[0].speaker_id, 1);
        assert_eq!(result[1].speaker_id, 2);
        // The third segment is close to the first cluster.
        assert_eq!(result[2].speaker_id, 1);
        assert_eq!(result[0].start_ms, 0);
        assert_eq!(result[0].end_ms, 1000);
    }

    #[test]
    fn merges_adjacent_same_speaker_segments() {
        let segments = [
            SpeakerSegment {
                start_ms: 0,
                end_ms: 1000,
                speaker_id: 1,
            },
            SpeakerSegment {
                start_ms: 2000,
                end_ms: 3000,
                speaker_id: 1,
            },
            SpeakerSegment {
                start_ms: 6000,
                end_ms: 7000,
                speaker_id: 1,
            },
            SpeakerSegment {
                start_ms: 7100,
                end_ms: 8000,
                speaker_id: 2,
            },
        ];
        let merged = merge_segments(&segments);
        assert_eq!(merged.len(), 3);
        assert_eq!(merged[0].end_ms, 3000);
        assert_eq!(merged[1].start_ms, 6000);
    }

    #[test]
    fn creating_without_a_model_reports_the_error() {
        let error = SpeakerEmbedding::create(std::path::Path::new("missing.onnx"), 2).unwrap_err();
        assert!(
            error == "Speaker embedding model not found"
                || error == "sherpa-onnx support is not linked in this build",
            "unexpected error: {error}"
        );
    }
}
