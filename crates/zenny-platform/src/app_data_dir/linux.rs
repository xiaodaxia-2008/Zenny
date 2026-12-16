use std::path::PathBuf;

/// `$XDG_DATA_HOME/ZenShawn/Zenny`, `~/.local/share/ZenShawn/Zenny`, or
/// `.ZennyData` under the current directory.
pub fn app_data_dir() -> PathBuf {
    if let Some(override_dir) = std::env::var_os("ZENNY_DATA_DIR").filter(|dir| !dir.is_empty()) {
        return PathBuf::from(override_dir);
    }
    if let Some(xdg) = std::env::var_os("XDG_DATA_HOME").filter(|dir| !dir.is_empty()) {
        return PathBuf::from(xdg).join("ZenShawn").join("Zenny");
    }
    if let Some(home) = std::env::var_os("HOME").filter(|dir| !dir.is_empty()) {
        return PathBuf::from(home)
            .join(".local")
            .join("share")
            .join("ZenShawn")
            .join("Zenny");
    }
    std::env::current_dir()
        .unwrap_or_else(|_| PathBuf::from("."))
        .join(".ZennyData")
}
