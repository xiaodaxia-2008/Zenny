use std::path::PathBuf;

/// `%APPDATA%\ZenShawn\Zenny`, or `.ZennyData` under the current directory.
///
/// The C++ version asks `SHGetKnownFolderPath(FOLDERID_RoamingAppData)` first;
/// `APPDATA` is the same folder for a normally logged-in user.
pub fn app_data_dir() -> PathBuf {
    if let Some(override_dir) = std::env::var_os("ZENNY_DATA_DIR").filter(|dir| !dir.is_empty()) {
        return PathBuf::from(override_dir);
    }
    if let Some(app_data) = std::env::var_os("APPDATA").filter(|dir| !dir.is_empty()) {
        return PathBuf::from(app_data).join("ZenShawn").join("Zenny");
    }
    std::env::current_dir()
        .unwrap_or_else(|_| PathBuf::from("."))
        .join(".ZennyData")
}
