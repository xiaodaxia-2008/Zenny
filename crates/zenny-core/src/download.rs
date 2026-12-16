//! File download, ported from `src/core/download.cpp`.
//!
//! The payload is written to a private temporary directory next to the
//! destination and renamed into place only when complete, so a cancelled or
//! failed download never leaves a partial file behind.

use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use tokio::io::AsyncWriteExt;

use crate::cancel::CancelToken;

/// Progress callback: (received bytes, total bytes or 0 when unknown).
pub type ProgressCallback = Arc<dyn Fn(u64, u64) + Send + Sync>;

/// Options for [`download_file`].
#[derive(Clone)]
pub struct DownloadOptions {
    pub url: String,
    pub destination: PathBuf,
    pub timeout: Duration,
    pub progress: Option<ProgressCallback>,
    pub cancellation: CancelToken,
}

impl DownloadOptions {
    pub fn new(url: impl Into<String>, destination: impl Into<PathBuf>) -> Self {
        Self {
            url: url.into(),
            destination: destination.into(),
            timeout: Duration::from_secs(600),
            progress: None,
            cancellation: CancelToken::new(),
        }
    }
}

/// Downloads `options.url` into `options.destination`, replacing it on success.
pub async fn download_file(
    client: &reqwest::Client,
    options: &DownloadOptions,
) -> Result<(), String> {
    if (!options.url.starts_with("https://") && !options.url.starts_with("http://"))
        || options.destination.as_os_str().is_empty()
        || options.timeout.is_zero()
    {
        return Err("Invalid download options".to_owned());
    }
    if options.cancellation.is_cancelled() {
        return Err("Download cancelled".to_owned());
    }
    let parent = options
        .destination
        .parent()
        .filter(|parent| !parent.as_os_str().is_empty())
        .unwrap_or_else(|| Path::new("."));
    let temporary = create_temporary_directory(parent)?;
    let result = download_into(client, options, &temporary).await;
    let _ = tokio::fs::remove_dir_all(&temporary).await;
    result
}

async fn download_into(
    client: &reqwest::Client,
    options: &DownloadOptions,
    temporary_directory: &Path,
) -> Result<(), String> {
    let temporary_file = temporary_directory.join("download");
    let mut output = tokio::fs::File::create(&temporary_file)
        .await
        .map_err(|_| "Cannot create download file".to_owned())?;
    let mut response = client
        .get(&options.url)
        .timeout(options.timeout)
        .send()
        .await
        .map_err(|error| error.to_string())?;
    let status = response.status();
    if !status.is_success() {
        return Err(format!("HTTP status {}", status.as_u16()));
    }
    let total = response.content_length().unwrap_or(0);
    let mut received = 0u64;
    while let Some(chunk) = response.chunk().await.map_err(|error| error.to_string())? {
        if options.cancellation.is_cancelled() {
            return Err("Download cancelled".to_owned());
        }
        output
            .write_all(&chunk)
            .await
            .map_err(|_| "Cannot finish writing download file".to_owned())?;
        received += chunk.len() as u64;
        if let Some(progress) = &options.progress {
            progress(received, total);
        }
    }
    output
        .flush()
        .await
        .map_err(|_| "Cannot finish writing download file".to_owned())?;
    output
        .sync_all()
        .await
        .map_err(|_| "Cannot finish writing download file".to_owned())?;
    drop(output);
    if options.cancellation.is_cancelled() {
        return Err("Download cancelled".to_owned());
    }
    tokio::fs::rename(&temporary_file, &options.destination)
        .await
        .map_err(|error| format!("Cannot replace download file: {error}"))
}

fn create_temporary_directory(parent: &Path) -> Result<PathBuf, String> {
    for _ in 0..32 {
        let candidate = parent.join(format!(
            ".zenny-download-{}-{}",
            unique_suffix(),
            unique_suffix()
        ));
        match std::fs::create_dir(&candidate) {
            Ok(()) => return Ok(candidate),
            Err(_) => continue,
        }
    }
    Err("Cannot create temporary download directory".to_owned())
}

fn unique_suffix() -> u64 {
    static COUNTER: AtomicU64 = AtomicU64::new(0);
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .subsec_nanos() as u64;
    nanos ^ (u64::from(std::process::id()) << 32) ^ COUNTER.fetch_add(1, Ordering::Relaxed)
}
