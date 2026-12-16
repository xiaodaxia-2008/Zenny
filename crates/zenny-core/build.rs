//! Locates the prebuilt sherpa-onnx static libraries and links them.
//!
//! Search order, mirroring `cmake/SherpaOnnxRelease.cmake`:
//! 1. `SHERPA_ONNX_LIB_DIR` (an extracted `.../lib` directory),
//! 2. an extracted `third_parties/sherpa-onnx/*/lib`,
//! 3. the release archive `third_parties/sherpa-onnx/*.tar.bz2`, unpacked once
//!    into `target/sherpa-onnx`.
//!
//! When nothing is found the crate still builds; `asr` then compiles without
//! the FFI (`cfg(sherpa_onnx)` is off) and reports that support is not linked.

use std::path::{Path, PathBuf};

fn main() {
    println!("cargo:rustc-check-cfg=cfg(sherpa_onnx)");
    println!("cargo:rerun-if-env-changed=SHERPA_ONNX_LIB_DIR");
    if std::env::var_os("CARGO_FEATURE_SHERPA_ONNX").is_none() {
        return;
    }
    let manifest = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap());
    let repository = manifest
        .parent()
        .and_then(Path::parent)
        .expect("crate lives two levels below the repository")
        .to_path_buf();
    let include = repository
        .join("third_parties")
        .join("sherpa-onnx")
        .join("include");
    println!("cargo:rerun-if-changed={}", include.display());

    let Some(lib_dir) = find_lib_dir(&repository) else {
        return;
    };
    link_sherpa(&lib_dir);
    build_shim(&include);
    println!("cargo:rustc-cfg=sherpa_onnx");
}

fn find_lib_dir(repository: &Path) -> Option<PathBuf> {
    if let Some(dir) = std::env::var_os("SHERPA_ONNX_LIB_DIR") {
        let dir = PathBuf::from(dir);
        if has_any_library(&dir) {
            return Some(dir);
        }
    }
    let third_party = repository.join("third_parties").join("sherpa-onnx");
    if let Some(dir) = find_extracted(&third_party) {
        return Some(dir);
    }
    let archive = std::fs::read_dir(&third_party)
        .ok()?
        .filter_map(Result::ok)
        .map(|entry| entry.path())
        .find(|path| path.extension().is_some_and(|extension| extension == "bz2"))?;
    let target = std::env::var_os("CARGO_TARGET_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| repository.join("target"))
        .join("sherpa-onnx");
    extract(&archive, &target).ok()?;
    find_extracted(&target)
}

fn has_any_library(dir: &Path) -> bool {
    dir.join("sherpa-onnx-c-api.lib").is_file() || dir.join("libsherpa-onnx-c-api.a").is_file()
}

fn find_extracted(root: &Path) -> Option<PathBuf> {
    let direct = root.join("lib");
    if has_any_library(&direct) {
        return Some(direct);
    }
    for entry in std::fs::read_dir(root).ok()?.filter_map(Result::ok) {
        let candidate = entry.path().join("lib");
        if has_any_library(&candidate) {
            return Some(candidate);
        }
    }
    None
}

fn extract(archive: &Path, destination: &Path) -> std::io::Result<()> {
    std::fs::create_dir_all(destination)?;
    let file = std::fs::File::open(archive)?;
    let decoder = bzip2::read::BzDecoder::new(file);
    let mut tar = tar::Archive::new(decoder);
    tar.unpack(destination)
}

fn link_sherpa(lib_dir: &Path) {
    println!("cargo:rustc-link-search=native={}", lib_dir.display());
    // Same order as ZENNY_SHERPA_ONNX_LIBS in SherpaOnnxRelease.cmake.
    for library in [
        "sherpa-onnx-c-api",
        "sherpa-onnx-cxx-api",
        "sherpa-onnx-core",
        "sherpa-onnx-kaldifst-core",
        "sherpa-onnx-fstfar",
        "sherpa-onnx-fst",
        "kaldi-decoder-core",
        "kaldi-native-fbank-core",
        "ssentencepiece_core",
        "kissfft-float",
        "onnxruntime",
        "espeak-ng",
        "piper_phonemize",
        "ucd",
    ] {
        println!("cargo:rustc-link-lib=static={library}");
    }
    let target = std::env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    if target == "windows" {
        if let Some(runtime) = msvc_runtime_lib_dir() {
            println!("cargo:rustc-link-search=native={}", runtime.display());
        }
        for library in [
            "ws2_32",
            "bcrypt",
            "advapi32",
            "userenv",
            "msvcprt",
            "vcruntime",
        ] {
            println!("cargo:rustc-link-lib={library}");
        }
    } else {
        println!("cargo:rustc-link-lib=pthread");
        println!("cargo:rustc-link-lib=dl");
        println!("cargo:rustc-link-lib=m");
    }
}

/// Directory with the MSVC C++ runtime import libraries (`msvcprt.lib`),
/// derived from the compiler cc located: `<MSVC>/bin/HostX64/x64/cl.exe` means
/// `<MSVC>/lib/x64`.
fn msvc_runtime_lib_dir() -> Option<PathBuf> {
    let target = std::env::var("TARGET").ok()?;
    let tool = cc::windows_registry::find_tool(&target, "cl.exe")?;
    let binary = tool.path().parent()?.to_path_buf();
    let root = binary.parent()?.parent()?.parent()?;
    let library = root.join("lib").join("x64");
    library.is_dir().then(|| library.to_path_buf())
}

fn build_shim(include: &Path) {
    cc::Build::new()
        .file("src/asr/shim.c")
        .include(include)
        .warnings(false)
        .compile("zenny_asr_shim");
    println!("cargo:rerun-if-changed=src/asr/shim.c");
}
