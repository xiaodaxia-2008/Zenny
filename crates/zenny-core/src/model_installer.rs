//! Background model installation, ported from `src/core/model_installer.cpp`.
//!
//! A request is validated, downloaded into a hidden staging directory next to
//! the model root, extracted, checked for its required files and only then
//! renamed into place. Progress is exposed through [`ModelInstaller::status`]
//! and the whole run can be cancelled.

use std::path::{Component, Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use serde::Serialize;

use crate::archive::extract_archive;
use crate::cancel::CancelToken;
use crate::download::{DownloadOptions, download_file};

/// Progress snapshot returned by `GET /api/models/install`.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize)]
pub struct ModelInstallStatus {
    pub running: bool,
    pub id: String,
    pub received: u64,
    pub total: u64,
    pub phase: String,
    pub error: String,
}

/// One installation request.
#[derive(Debug, Clone)]
pub struct ModelInstallRequest {
    pub id: String,
    pub url: String,
    /// Model directory name, a single relative component.
    pub directory: String,
    pub models_root: PathBuf,
    pub required_files: Vec<String>,
}

/// Cloneable handle to the installer shared by HTTP workers.
#[derive(Clone, Default)]
pub struct ModelInstaller {
    inner: Arc<InstallerInner>,
}

#[derive(Default)]
struct InstallerInner {
    status: Mutex<ModelInstallStatus>,
    cancellation: Mutex<CancelToken>,
}

impl ModelInstaller {
    pub fn status(&self) -> ModelInstallStatus {
        self.inner
            .status
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner())
            .clone()
    }

    /// Asks the running installation to stop; safe when nothing runs.
    pub fn cancel(&self) {
        self.inner
            .cancellation
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner())
            .cancel();
    }

    /// Validates and starts an installation on the current Tokio runtime.
    pub fn start(&self, request: ModelInstallRequest) -> Result<(), String> {
        let name = Path::new(&request.directory);
        if request.id.is_empty()
            || !safe_relative(name)
            || name.components().count() != 1
            || request.models_root.as_os_str().is_empty()
            || request.required_files.is_empty()
        {
            return Err("invalid model installation request".to_owned());
        }
        for file in &request.required_files {
            if !safe_relative(Path::new(file)) {
                return Err("invalid model file path".to_owned());
            }
        }
        {
            let mut status = self
                .inner
                .status
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            if status.running {
                return Err("a model download is already running".to_owned());
            }
            *status = ModelInstallStatus {
                running: true,
                id: request.id.clone(),
                phase: "downloading".to_owned(),
                ..ModelInstallStatus::default()
            };
        }
        let cancellation = CancelToken::new();
        *self
            .inner
            .cancellation
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()) = cancellation.clone();
        let installer = self.clone();
        tokio::spawn(async move {
            let outcome = installer.install(&request, &cancellation).await;
            let mut status = installer
                .inner
                .status
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            status.running = false;
            match outcome {
                Ok(()) => {
                    status.phase = "complete".to_owned();
                    status.error.clear();
                }
                Err(error) => {
                    status.phase = "failed".to_owned();
                    status.error = error;
                }
            }
        });
        Ok(())
    }

    async fn install(
        &self,
        request: &ModelInstallRequest,
        cancellation: &CancelToken,
    ) -> Result<(), String> {
        tokio::fs::create_dir_all(&request.models_root)
            .await
            .map_err(|error| error.to_string())?;
        let target = request.models_root.join(&request.directory);
        if tokio::fs::try_exists(&target).await.unwrap_or(false) {
            return Err("model directory already exists".to_owned());
        }
        let staging = create_staging_directory(&request.models_root)?;
        let result = self.install_into(request, cancellation, &staging).await;
        let _ = tokio::fs::remove_dir_all(&staging).await;
        result
    }

    async fn install_into(
        &self,
        request: &ModelInstallRequest,
        cancellation: &CancelToken,
        staging: &Path,
    ) -> Result<(), String> {
        let archive = staging.join("model.archive");
        let installer = self.clone();
        let progress: crate::download::ProgressCallback = Arc::new(move |received, total| {
            let mut status = installer
                .inner
                .status
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner());
            status.received = received;
            status.total = total;
        });
        let mut download = DownloadOptions::new(&request.url, &archive);
        download.timeout = Duration::from_secs(600);
        download.progress = Some(progress);
        download.cancellation = cancellation.clone();
        let client = reqwest::Client::builder()
            .connect_timeout(Duration::from_secs(30))
            .build()
            .map_err(|error| error.to_string())?;
        download_file(&client, &download).await?;

        self.set_phase("extracting");
        let extracted = staging.join("extracted");
        let archive_for_extraction = archive.clone();
        let cancellation_for_extraction = cancellation.clone();
        tokio::task::spawn_blocking(move || {
            extract_archive(
                &archive_for_extraction,
                &extracted,
                &cancellation_for_extraction,
            )
        })
        .await
        .map_err(|error| error.to_string())??;

        if cancellation.is_cancelled() {
            return Err("installation cancelled".to_owned());
        }
        let source = staging.join("extracted").join(&request.directory);
        for file in &request.required_files {
            if !source.join(file).exists() {
                return Err("downloaded model is missing required files".to_owned());
            }
        }
        let target = request.models_root.join(&request.directory);
        if target.exists() {
            return Err("model directory already exists".to_owned());
        }
        tokio::fs::rename(&source, &target)
            .await
            .map_err(|error| error.to_string())
    }

    fn set_phase(&self, phase: &str) {
        self.inner
            .status
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner())
            .phase = phase.to_owned();
    }
}

/// A single normal path component: no root, no `.`/`..`, no empty path.
fn safe_relative(path: &Path) -> bool {
    !path.as_os_str().is_empty()
        && !path.is_absolute()
        && path
            .components()
            .all(|component| matches!(component, Component::Normal(_)))
}

fn create_staging_directory(models_root: &Path) -> Result<PathBuf, String> {
    for attempt in 0..32 {
        let candidate =
            models_root.join(format!(".zenny-install-{}-{attempt}", std::process::id()));
        match std::fs::create_dir(&candidate) {
            Ok(()) => return Ok(candidate),
            Err(_) => continue,
        }
    }
    Err("cannot create temporary model directory".to_owned())
}

#[cfg(test)]
mod tests {
    use std::io::Write;
    use std::path::PathBuf;
    use std::time::Duration;

    use tempfile::TempDir;

    use super::{ModelInstallRequest, ModelInstaller};

    fn tar_gz(entries: &[(&str, &[u8])]) -> Vec<u8> {
        let mut builder = tar::Builder::new(Vec::new());
        for (name, data) in entries {
            let mut header = tar::Header::new_gnu();
            header.set_size(data.len() as u64);
            header.set_mode(0o644);
            header.set_cksum();
            builder.append_data(&mut header, *name, *data).unwrap();
        }
        let tar = builder.into_inner().unwrap();
        let mut encoder = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::default());
        encoder.write_all(&tar).unwrap();
        encoder.finish().unwrap()
    }

    async fn serve(bytes: Vec<u8>) -> String {
        use axum::body::Body;
        use axum::http::header;
        use axum::routing::get;

        let app = axum::Router::new().route(
            "/model",
            get(move || {
                let bytes = bytes.clone();
                async move {
                    (
                        [(header::CONTENT_TYPE, "application/octet-stream")],
                        Body::from(bytes),
                    )
                }
            }),
        );
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let address = listener.local_addr().unwrap();
        tokio::spawn(async move {
            axum::serve(listener, app).await.unwrap();
        });
        format!("http://{address}/model")
    }

    #[tokio::test]
    async fn installs_a_model_archive() {
        let dir = TempDir::new().unwrap();
        let url = serve(tar_gz(&[
            ("tiny/model.onnx", b"model"),
            ("tiny/tokens.txt", b"tokens"),
        ]))
        .await;
        let installer = ModelInstaller::default();
        installer
            .start(ModelInstallRequest {
                id: "tiny".to_owned(),
                url,
                directory: "tiny".to_owned(),
                models_root: dir.path().join("models"),
                required_files: vec!["model.onnx".to_owned(), "tokens.txt".to_owned()],
            })
            .unwrap();
        let mut status = installer.status();
        for _ in 0..200 {
            if !status.running {
                break;
            }
            tokio::time::sleep(Duration::from_millis(20)).await;
            status = installer.status();
        }
        assert_eq!(status.phase, "complete", "status: {status:?}");
        assert_eq!(
            std::fs::read(dir.path().join("models/tiny/model.onnx")).unwrap(),
            b"model"
        );
        assert_eq!(
            std::fs::read(dir.path().join("models/tiny/tokens.txt")).unwrap(),
            b"tokens"
        );
    }

    #[tokio::test]
    async fn rejects_an_existing_model_directory() {
        let dir = TempDir::new().unwrap();
        std::fs::create_dir_all(dir.path().join("models/tiny")).unwrap();
        let installer = ModelInstaller::default();
        installer
            .start(ModelInstallRequest {
                id: "tiny".to_owned(),
                url: "http://127.0.0.1:1/model".to_owned(),
                directory: "tiny".to_owned(),
                models_root: dir.path().join("models"),
                required_files: vec!["model.onnx".to_owned()],
            })
            .unwrap();
        let mut status = installer.status();
        for _ in 0..200 {
            if !status.running {
                break;
            }
            tokio::time::sleep(Duration::from_millis(20)).await;
            status = installer.status();
        }
        assert_eq!(status.phase, "failed");
        assert_eq!(status.error, "model directory already exists");
    }

    #[test]
    fn rejects_unsafe_requests() {
        let installer = ModelInstaller::default();
        let request = ModelInstallRequest {
            id: "x".to_owned(),
            url: "https://example.com/model".to_owned(),
            directory: "../escape".to_owned(),
            models_root: PathBuf::from("models"),
            required_files: vec!["model.onnx".to_owned()],
        };
        assert_eq!(
            installer.start(request).unwrap_err(),
            "invalid model installation request"
        );
        assert_eq!(installer.status(), super::ModelInstallStatus::default());
    }
}
