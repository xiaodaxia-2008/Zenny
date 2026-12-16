//! Microphone capture through cpal, replacing `miniaudio_capture.cpp`.
//!
//! The cpal stream is not `Send`, so it lives on a dedicated audio thread.
//! Samples cross into the owner through a lock-free ring buffer: the audio
//! callback only pushes, never allocates or locks.

use std::sync::mpsc::{self, Sender};
use std::thread::JoinHandle;

use cpal::traits::{DeviceTrait, HostTrait, StreamTrait};
use ringbuf::traits::{Consumer, Producer, Split};
use ringbuf::{HeapCons, HeapProd, HeapRb};

/// Native format of the capture device.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct AudioFormat {
    pub sample_rate: u32,
    pub channels: u16,
}

/// A running capture. Call [`Recorder::stop`] (or drop it) to end recording.
pub struct Recorder {
    stop: Option<Sender<()>>,
    worker: Option<JoinHandle<()>>,
    consumer: HeapCons<f32>,
    format: AudioFormat,
}

impl Recorder {
    /// Opens the named input device, or the default one.
    pub fn start(device_name: Option<&str>) -> Result<Self, String> {
        let host = cpal::default_host();
        let device = match device_name {
            Some(name) => host
                .input_devices()
                .map_err(|error| error.to_string())?
                .find(|device| {
                    device
                        .description()
                        .ok()
                        .is_some_and(|description| description.name() == name)
                })
                .ok_or_else(|| format!("input device not found: {name}"))?,
            None => host
                .default_input_device()
                .ok_or_else(|| "no input device available".to_owned())?,
        };
        let supported = device
            .default_input_config()
            .map_err(|error| error.to_string())?;
        let format = AudioFormat {
            sample_rate: supported.sample_rate(),
            channels: supported.channels(),
        };
        let (producer, consumer) = HeapRb::<f32>::new(1 << 16).split();
        let (stop_tx, stop_rx) = mpsc::channel();
        let (ready_tx, ready_rx) = mpsc::channel();
        let worker =
            std::thread::spawn(
                move || match build_input_stream(&device, &supported, producer) {
                    Ok(stream) => {
                        if let Err(error) = stream.play() {
                            let _ = ready_tx.send(Err(error.to_string()));
                            return;
                        }
                        let _ = ready_tx.send(Ok(()));
                        let _ = stop_rx.recv();
                        drop(stream);
                    }
                    Err(error) => {
                        let _ = ready_tx.send(Err(error));
                    }
                },
            );
        ready_rx
            .recv()
            .map_err(|_| "audio capture thread failed".to_owned())??;
        Ok(Self {
            stop: Some(stop_tx),
            worker: Some(worker),
            consumer,
            format,
        })
    }

    pub fn format(&self) -> AudioFormat {
        self.format
    }

    /// Drains captured samples as mono 16-bit PCM at the capture rate.
    pub fn drain(&mut self) -> Vec<i16> {
        let channels = usize::from(self.format.channels.max(1));
        let mut frames = Vec::new();
        let mut frame = Vec::with_capacity(channels);
        while let Some(sample) = self.consumer.try_pop() {
            frame.push(sample);
            if frame.len() == channels {
                let mono = frame.iter().sum::<f32>() / channels as f32;
                frames.push((mono.clamp(-1.0, 1.0) * 32_767.0).round() as i16);
                frame.clear();
            }
        }
        frames
    }

    /// Stops the stream and returns the remaining samples.
    pub fn stop(mut self) -> Vec<i16> {
        self.shutdown();
        self.drain()
    }

    fn shutdown(&mut self) {
        if let Some(stop) = self.stop.take() {
            let _ = stop.send(());
        }
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

impl Drop for Recorder {
    fn drop(&mut self) {
        self.shutdown();
    }
}

trait ToF32: cpal::SizedSample {
    fn to_f32(self) -> f32;
}

impl ToF32 for f32 {
    fn to_f32(self) -> f32 {
        self
    }
}

impl ToF32 for i16 {
    fn to_f32(self) -> f32 {
        f32::from(self) / 32_768.0
    }
}

impl ToF32 for u16 {
    fn to_f32(self) -> f32 {
        (f32::from(self) - 32_768.0) / 32_768.0
    }
}

impl ToF32 for i32 {
    fn to_f32(self) -> f32 {
        self as f32 / 2_147_483_648.0
    }
}

fn build_input_stream(
    device: &cpal::Device,
    supported: &cpal::SupportedStreamConfig,
    producer: HeapProd<f32>,
) -> Result<cpal::Stream, String> {
    match supported.sample_format() {
        cpal::SampleFormat::F32 => build_typed_stream::<f32>(device, supported, producer),
        cpal::SampleFormat::I16 => build_typed_stream::<i16>(device, supported, producer),
        cpal::SampleFormat::U16 => build_typed_stream::<u16>(device, supported, producer),
        cpal::SampleFormat::I32 => build_typed_stream::<i32>(device, supported, producer),
        format => Err(format!("unsupported sample format: {format}")),
    }
}

fn build_typed_stream<T: ToF32>(
    device: &cpal::Device,
    supported: &cpal::SupportedStreamConfig,
    mut producer: HeapProd<f32>,
) -> Result<cpal::Stream, String> {
    let config = supported.config();
    let on_error = |error| eprintln!("audio capture error: {error}");
    device
        .build_input_stream(
            config,
            move |data: &[T], _| {
                for sample in data {
                    // A full buffer drops samples instead of blocking the
                    // audio callback.
                    let _ = producer.try_push(sample.to_f32());
                }
            },
            on_error,
            None,
        )
        .map_err(|error| error.to_string())
}

#[cfg(test)]
mod tests {
    use super::Recorder;

    #[test]
    fn records_from_the_default_device_when_available() {
        let Ok(recorder) = Recorder::start(None) else {
            eprintln!("skipping: no input device in this environment");
            return;
        };
        let format = recorder.format();
        assert!(format.sample_rate > 0);
        assert!(format.channels > 0);
        std::thread::sleep(std::time::Duration::from_millis(300));
        let samples = recorder.stop();
        println!(
            "captured {} mono samples at {} Hz",
            samples.len(),
            format.sample_rate
        );
    }
}
