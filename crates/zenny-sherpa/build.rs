//! Restricts the DLL's export table to the C ABI in `zenny_sherpa.def`.
//!
//! Without it the statically linked sherpa-onnx libraries (espeak, piper, …)
//! would export hundreds of C++ symbols into the host process.

fn main() {
    let manifest_dir = std::env::var("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR");
    let def = std::path::Path::new(&manifest_dir).join("zenny_sherpa.def");
    println!("cargo:rerun-if-changed={}", def.display());
    // Only the cdylib link step: a plain link-arg would also hit the test
    // harness and turn it into a broken DLL.
    println!("cargo:rustc-cdylib-link-arg=/DEF:{}", def.display());
}
