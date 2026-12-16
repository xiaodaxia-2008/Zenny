//! Archive extraction, ported from `src/core/archive.cpp`.
//!
//! Supports the formats Zenny downloads in practice: `.tar.gz`, `.tar.bz2`,
//! `.zip` and plain `.tar`, detected by magic bytes rather than by extension.
//! Entry paths are validated like the C++ code: absolute paths, Windows
//! separators, drive letters and `..` are rejected, and the destination tree
//! is never followed through a symbolic link.

use std::fs::{self, File};
use std::io::{self, Read, Seek, SeekFrom};
use std::path::{Component, Path, PathBuf};

use crate::cancel::CancelToken;

/// Extracts `archive_path` into `destination`, creating it when missing.
pub fn extract_archive(
    archive_path: &Path,
    destination: &Path,
    cancellation: &CancelToken,
) -> Result<(), String> {
    fs::create_dir_all(destination).map_err(|error| error.to_string())?;
    let root = fs::canonicalize(destination).map_err(|error| error.to_string())?;
    let mut file = File::open(archive_path).map_err(|_| "Cannot open archive".to_owned())?;
    let mut magic = [0u8; 4];
    let read = file.read(&mut magic).map_err(|error| error.to_string())?;
    file.seek(SeekFrom::Start(0))
        .map_err(|error| error.to_string())?;
    let magic = &magic[..read];
    if magic.starts_with(&[0x1f, 0x8b]) {
        extract_tar(flate2::read::GzDecoder::new(file), &root, cancellation)
    } else if magic.starts_with(b"BZh") {
        extract_tar(bzip2::read::BzDecoder::new(file), &root, cancellation)
    } else if magic.starts_with(b"PK\x03\x04") {
        extract_zip(file, &root, cancellation)
    } else {
        extract_tar(file, &root, cancellation)
    }
}

fn extract_tar(reader: impl Read, root: &Path, cancellation: &CancelToken) -> Result<(), String> {
    let mut archive = tar::Archive::new(reader);
    let entries = archive.entries().map_err(|error| error.to_string())?;
    for entry in entries {
        if cancellation.is_cancelled() {
            return Err("installation cancelled".to_owned());
        }
        let mut entry = entry.map_err(|error| error.to_string())?;
        let path = entry
            .path()
            .map_err(|_| "Unsafe archive entry path".to_owned())?
            .to_path_buf();
        let relative = safe_path(&path)?;
        let entry_type = entry.header().entry_type();
        if entry_type.is_dir() {
            ensure_directory(root, &relative)?;
            continue;
        }
        if !entry_type.is_file() {
            // Symbolic links, hard links and device nodes are never extracted.
            continue;
        }
        if relative.as_os_str().is_empty() {
            return Err("Invalid archive filename".to_owned());
        }
        ensure_directory(root, relative.parent().unwrap_or_else(|| Path::new("")))?;
        let output_path = root.join(&relative);
        reject_symlink(&output_path)?;
        let mut output =
            File::create(&output_path).map_err(|_| "Cannot write archive entry".to_owned())?;
        io::copy(&mut entry, &mut output).map_err(|_| "Cannot write archive entry".to_owned())?;
        output
            .sync_all()
            .map_err(|_| "Cannot finish archive entry".to_owned())?;
    }
    Ok(())
}

fn extract_zip(file: File, root: &Path, cancellation: &CancelToken) -> Result<(), String> {
    let mut archive = zip::ZipArchive::new(file).map_err(|error| error.to_string())?;
    for index in 0..archive.len() {
        if cancellation.is_cancelled() {
            return Err("installation cancelled".to_owned());
        }
        let mut entry = archive.by_index(index).map_err(|error| error.to_string())?;
        let Some(name) = entry.enclosed_name() else {
            return Err("Unsafe archive entry path".to_owned());
        };
        let relative = safe_path(&name)?;
        if entry.is_dir() {
            ensure_directory(root, &relative)?;
            continue;
        }
        if relative.as_os_str().is_empty() {
            return Err("Invalid archive filename".to_owned());
        }
        ensure_directory(root, relative.parent().unwrap_or_else(|| Path::new("")))?;
        let output_path = root.join(&relative);
        reject_symlink(&output_path)?;
        let mut output =
            File::create(&output_path).map_err(|_| "Cannot write archive entry".to_owned())?;
        io::copy(&mut entry, &mut output).map_err(|_| "Cannot write archive entry".to_owned())?;
        output
            .sync_all()
            .map_err(|_| "Cannot finish archive entry".to_owned())?;
    }
    Ok(())
}

/// Validates an entry name and returns it lexically normalized.
fn safe_path(path: &Path) -> Result<PathBuf, String> {
    let Some(text) = path.to_str() else {
        return Err("Unsafe archive entry path".to_owned());
    };
    if text.is_empty() {
        return Err("Empty archive entry name".to_owned());
    }
    if text.starts_with('/') || text.contains('\\') || text.contains(':') {
        return Err("Unsafe archive entry path".to_owned());
    }
    let mut normalized = PathBuf::new();
    for component in path.components() {
        match component {
            Component::Normal(part) => normalized.push(part),
            Component::CurDir => {}
            _ => return Err("Unsafe archive entry path".to_owned()),
        }
    }
    Ok(normalized)
}

/// Creates `root/relative` component by component, refusing symlinks.
fn ensure_directory(root: &Path, relative: &Path) -> Result<(), String> {
    let mut current = root.to_path_buf();
    for component in relative.components() {
        let Component::Normal(part) = component else {
            continue;
        };
        current.push(part);
        match fs::symlink_metadata(&current) {
            Ok(metadata) if metadata.file_type().is_symlink() => {
                return Err("Archive destination contains a symbolic link".to_owned());
            }
            Ok(_) => {}
            Err(error) if error.kind() == io::ErrorKind::NotFound => {
                fs::create_dir(&current).map_err(|error| error.to_string())?;
            }
            Err(error) => return Err(error.to_string()),
        }
        if !current.is_dir() {
            return Err("Archive destination is not a directory".to_owned());
        }
    }
    Ok(())
}

fn reject_symlink(path: &Path) -> Result<(), String> {
    match fs::symlink_metadata(path) {
        Ok(metadata) if metadata.file_type().is_symlink() => {
            Err("Archive destination is a symbolic link".to_owned())
        }
        Ok(_) => Ok(()),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(error.to_string()),
    }
}

#[cfg(test)]
mod tests {
    use std::io::Write;

    use tempfile::TempDir;

    use super::extract_archive;
    use crate::cancel::CancelToken;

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

    #[test]
    fn extracts_a_tar_gz() {
        let dir = TempDir::new().unwrap();
        let archive = dir.path().join("model.tar.gz");
        std::fs::write(
            &archive,
            tar_gz(&[
                ("tiny/model.onnx", b"model"),
                ("tiny/tokens.txt", b"tokens"),
            ]),
        )
        .unwrap();
        let destination = dir.path().join("extracted");
        extract_archive(&archive, &destination, &CancelToken::new()).unwrap();
        assert_eq!(
            std::fs::read(destination.join("tiny/model.onnx")).unwrap(),
            b"model"
        );
        assert_eq!(
            std::fs::read(destination.join("tiny/tokens.txt")).unwrap(),
            b"tokens"
        );
    }

    #[test]
    fn rejects_path_traversal() {
        use std::path::Path;

        use super::safe_path;

        assert_eq!(
            safe_path(Path::new("../evil.txt")).unwrap_err(),
            "Unsafe archive entry path"
        );
        assert_eq!(
            safe_path(Path::new("tiny/../../evil.txt")).unwrap_err(),
            "Unsafe archive entry path"
        );
        assert_eq!(
            safe_path(Path::new("/absolute.txt")).unwrap_err(),
            "Unsafe archive entry path"
        );
        assert_eq!(
            safe_path(Path::new("C:\\windows\\evil.txt")).unwrap_err(),
            "Unsafe archive entry path"
        );
        assert_eq!(
            safe_path(Path::new("./tiny/./model.onnx")).unwrap(),
            Path::new("tiny/model.onnx")
        );
    }

    #[test]
    fn stops_when_cancelled() {
        let dir = TempDir::new().unwrap();
        let archive = dir.path().join("model.tar.gz");
        std::fs::write(&archive, tar_gz(&[("tiny/model.onnx", b"model")])).unwrap();
        let cancellation = CancelToken::new();
        cancellation.cancel();
        let error =
            extract_archive(&archive, &dir.path().join("extracted"), &cancellation).unwrap_err();
        assert_eq!(error, "installation cancelled");
    }
}
