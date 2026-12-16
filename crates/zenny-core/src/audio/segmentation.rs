//! Silence-based audio segmentation, ported from `audio_segmentation.cpp`.
//!
//! Used to cut long recordings into utterance-sized chunks and as the VAD
//! fallback for speaker diarization.

/// A slice of the input audio.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct AudioSegment {
    pub start_sample: usize,
    pub sample_count: usize,
}

const MIN_SEGMENT_SECONDS: i64 = 5;

struct SilenceRun {
    midpoint: usize,
    sample_count: usize,
}

fn frame_rms(data: &[f32]) -> f32 {
    (data.iter().map(|sample| sample * sample).sum::<f32>() / data.len() as f32).sqrt()
}

fn silence_runs(
    samples: &[f32],
    sample_rate: i32,
    frame_ms: i32,
    min_silence_ms: i32,
    silence_threshold: f32,
) -> Vec<SilenceRun> {
    if sample_rate <= 0 || frame_ms <= 0 || min_silence_ms <= 0 {
        return Vec::new();
    }
    let frame_size = sample_rate as usize * frame_ms as usize / 1000;
    if frame_size == 0 || frame_size > samples.len() {
        return Vec::new();
    }
    let mut runs = Vec::new();
    let mut run_frames = 0usize;
    let mut run_start = 0usize;
    let required_frames = (min_silence_ms as usize / frame_ms as usize).max(1)
        + usize::from(min_silence_ms % frame_ms != 0);
    let append_run = |run_frames: usize, run_start: usize, runs: &mut Vec<SilenceRun>| {
        if run_frames >= required_frames {
            let sample_count = run_frames * frame_size;
            runs.push(SilenceRun {
                midpoint: run_start + sample_count / 2,
                sample_count,
            });
        }
    };
    let mut offset = 0;
    while offset + frame_size <= samples.len() {
        if frame_rms(&samples[offset..offset + frame_size]) < silence_threshold {
            if run_frames == 0 {
                run_start = offset;
            }
            run_frames += 1;
        } else {
            append_run(run_frames, run_start, &mut runs);
            run_frames = 0;
        }
        offset += frame_size;
    }
    append_run(run_frames, run_start, &mut runs);
    runs
}

/// Midpoints of silences at least `min_silence_ms` long.
pub fn find_silence_splits(
    samples: &[f32],
    sample_rate: i32,
    frame_ms: i32,
    min_silence_ms: i32,
    silence_threshold: f32,
) -> Vec<usize> {
    silence_runs(
        samples,
        sample_rate,
        frame_ms,
        min_silence_ms,
        silence_threshold,
    )
    .into_iter()
    .map(|run| run.midpoint)
    .collect()
}

/// Midpoint of the longest silence between `min_sample` and `max_sample`,
/// or 0 when none exists.
pub fn find_best_silence_split(
    samples: &[f32],
    sample_rate: i32,
    min_sample: usize,
    max_sample: usize,
    frame_ms: i32,
    min_silence_ms: i32,
    silence_threshold: f32,
) -> usize {
    let max_sample = max_sample.min(samples.len());
    let min_sample = min_sample.min(max_sample);
    let mut best = SilenceRun {
        midpoint: 0,
        sample_count: 0,
    };
    for run in silence_runs(
        &samples[..max_sample],
        sample_rate,
        frame_ms,
        min_silence_ms,
        silence_threshold,
    ) {
        if run.midpoint < min_sample {
            continue;
        }
        if run.sample_count > best.sample_count
            || (run.sample_count == best.sample_count && run.midpoint > best.midpoint)
        {
            best = run;
        }
    }
    best.midpoint
}

/// Midpoint of the latest silence between `min_sample` and `max_sample`,
/// or 0 when none exists.
pub fn find_latest_silence_split(
    samples: &[f32],
    sample_rate: i32,
    min_sample: usize,
    max_sample: usize,
    frame_ms: i32,
    min_silence_ms: i32,
    silence_threshold: f32,
) -> usize {
    let max_sample = max_sample.min(samples.len());
    let min_sample = min_sample.min(max_sample);
    let mut latest = 0;
    for run in silence_runs(
        &samples[..max_sample],
        sample_rate,
        frame_ms,
        min_silence_ms,
        silence_threshold,
    ) {
        if run.midpoint >= min_sample {
            latest = run.midpoint;
        }
    }
    latest
}

/// Packs speech into chunks of at most `max_chunk_seconds`, splitting at
/// silences when possible and at the hard limit otherwise.
pub fn segment_audio_by_silence(
    samples: &[f32],
    sample_rate: i32,
    max_chunk_seconds: i32,
    frame_ms: i32,
    min_silence_ms: i32,
    silence_threshold: f32,
) -> Vec<AudioSegment> {
    let mut blocks = Vec::new();
    if samples.is_empty() || sample_rate <= 0 || max_chunk_seconds <= 0 {
        return blocks;
    }
    let max_samples = i64::from(max_chunk_seconds) * i64::from(sample_rate);
    let total = samples.len() as i64;
    if max_samples >= total {
        return vec![AudioSegment {
            start_sample: 0,
            sample_count: samples.len(),
        }];
    }
    let max_samples = max_samples as usize;
    let mut start = 0;
    while samples.len() - start > max_samples {
        let remaining = &samples[start..];
        let min_split = max_samples.min(MIN_SEGMENT_SECONDS as usize * sample_rate as usize);
        let mut split = find_best_silence_split(
            remaining,
            sample_rate,
            min_split,
            max_samples,
            frame_ms,
            min_silence_ms,
            silence_threshold,
        );
        if split == 0 {
            split = max_samples;
        }
        blocks.push(AudioSegment {
            start_sample: start,
            sample_count: split,
        });
        start += split;
    }
    blocks.push(AudioSegment {
        start_sample: start,
        sample_count: samples.len() - start,
    });
    blocks
}

#[cfg(test)]
mod tests {
    use super::{
        find_best_silence_split, find_latest_silence_split, find_silence_splits,
        segment_audio_by_silence,
    };

    /// 1 second of tone, 1 second of silence at a 1 kHz rate, repeated.
    fn speech_and_pause() -> Vec<f32> {
        let mut samples = Vec::new();
        for _ in 0..3 {
            samples.extend(std::iter::repeat_n(0.5, 1000));
            samples.extend(std::iter::repeat_n(0.0, 1000));
        }
        samples
    }

    #[test]
    fn finds_silence_midpoints() {
        let splits = find_silence_splits(&speech_and_pause(), 1000, 30, 300, 0.02);
        assert_eq!(splits, vec![1500, 3495, 5505]);
    }

    #[test]
    fn rejects_degenerate_inputs() {
        assert!(find_silence_splits(&[], 1000, 30, 300, 0.02).is_empty());
        assert!(find_silence_splits(&[0.0; 100], 0, 30, 300, 0.02).is_empty());
        assert!(find_silence_splits(&[0.0; 10], 1000, 30, 300, 0.02).is_empty());
    }

    #[test]
    fn picks_the_best_and_latest_split() {
        let samples = speech_and_pause();
        assert_eq!(
            find_best_silence_split(&samples, 1000, 900, 4000, 30, 300, 0.02),
            3495
        );
        assert_eq!(
            find_latest_silence_split(&samples, 1000, 900, 4000, 30, 300, 0.02),
            3495
        );
        assert_eq!(
            find_best_silence_split(&samples, 1000, 5600, 6000, 30, 300, 0.02),
            0
        );
    }

    #[test]
    fn segments_at_silences_when_possible() {
        let samples = speech_and_pause();
        let segments = segment_audio_by_silence(&samples, 1000, 2, 30, 300, 0.02);
        assert!(!segments.is_empty());
        assert_eq!(segments[0].start_sample, 0);
        assert!(segments[0].sample_count <= 2000);
        let covered: usize = segments.iter().map(|segment| segment.sample_count).sum();
        assert_eq!(covered, samples.len());
    }

    #[test]
    fn returns_one_segment_when_short_enough() {
        let segments = segment_audio_by_silence(&[0.0; 500], 1000, 15, 30, 300, 0.02);
        assert_eq!(segments.len(), 1);
        assert_eq!(segments[0].sample_count, 500);
    }
}
