//! Zenny headless CLI, ported from `src/cli/main.cpp`.
//!
//! Runs the HTTP service (or just validates/prints the configuration) with the
//! same options as the C++ CLI. Global hotkeys and the system tray join in the
//! platform phase, so `--no-hotkey` is accepted but currently a no-op.

use std::path::{Path, PathBuf};
use std::process::ExitCode;

use clap::Parser;
use zenny_core::service::{ServiceOptions, run_service};

#[derive(Debug, Parser)]
#[command(name = "ZennyCLI", version, about = "Zenny headless service")]
struct Arguments {
    /// Installation/data root (auto-detected if omitted)
    #[arg(long)]
    root: Option<PathBuf>,
    /// Model directory (default: ROOT/models)
    #[arg(long)]
    models_dir: Option<PathBuf>,
    /// User config override
    #[arg(long)]
    config_file: Option<PathBuf>,
    /// SQLite history file
    #[arg(long)]
    history_file: Option<PathBuf>,
    /// Loopback HTTP port
    #[arg(long, default_value_t = 8767, value_parser = clap::value_parser!(u16).range(1..))]
    port: u16,
    /// Loopback listen address (default: 127.0.0.1)
    #[arg(long, default_value = "127.0.0.1")]
    host: String,
    /// Allow browser requests from this exact origin
    #[arg(long)]
    allow_origin: Option<String>,
    /// Load and print public state, then exit
    #[arg(long)]
    print_state: bool,
    /// Load configuration, then exit
    #[arg(long)]
    validate: bool,
    /// Disable global recording shortcut
    #[arg(long)]
    no_hotkey: bool,
}

fn main() -> ExitCode {
    let arguments = Arguments::parse();
    let options = match service_options(arguments) {
        Ok(options) => options,
        Err(error) => {
            eprintln!("{error}");
            return ExitCode::FAILURE;
        }
    };
    match run_service(options) {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("{error}");
            ExitCode::FAILURE
        }
    }
}

fn service_options(arguments: Arguments) -> Result<ServiceOptions, String> {
    let root = match arguments.root {
        Some(root) => root,
        None => detect_root(std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."))),
    };
    Ok(ServiceOptions {
        root,
        models_dir: arguments.models_dir,
        config_file: arguments.config_file,
        history_file: arguments.history_file,
        port: arguments.port,
        listen_address: arguments.host,
        allowed_origin: arguments.allow_origin,
        print_state: arguments.print_state,
        validate_only: arguments.validate,
        no_hotkey: arguments.no_hotkey,
        version: env!("CARGO_PKG_VERSION").to_owned(),
        ..Default::default()
    })
}

fn has_root_markers(candidate: &Path) -> bool {
    candidate
        .join("resources")
        .join("misc")
        .join("config.json")
        .is_file()
        || candidate.join("models").is_dir()
}

/// Mirrors the C++ auto-detection: cwd, executable directory, then
/// `<exe dir>/../share/zenny`.
fn detect_root(fallback: PathBuf) -> PathBuf {
    if has_root_markers(&fallback) {
        return fallback;
    }
    if let Ok(executable) = std::env::current_exe()
        && let Some(directory) = executable.parent()
    {
        if has_root_markers(directory) {
            return directory.to_path_buf();
        }
        if let Some(share) = directory
            .parent()
            .map(|parent| parent.join("share").join("zenny"))
            && has_root_markers(&share)
        {
            return share;
        }
    }
    fallback
}
