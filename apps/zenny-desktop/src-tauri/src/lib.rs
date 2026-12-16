//! Tauri v2 desktop shell for Zenny.
//!
//! Phase 4 skeleton: single-instance handling, a tray icon and a main window
//! whose frontend reads the application state from `zenny-core` through the
//! `app_state` command. The settings/history/chat pages and the AI screen
//! assistant grow on top of this.

use tauri::menu::{Menu, MenuItem};
use tauri::tray::{MouseButton, MouseButtonState, TrayIconBuilder, TrayIconEvent};
use tauri::Manager;

/// Returns the public application state, read through the shared config store.
#[tauri::command]
fn app_state() -> Result<serde_json::Value, String> {
    let defaults: serde_json::Value = serde_json::from_str(zenny_core::config::DEFAULT_CONFIG_JSON)
        .map_err(|error| error.to_string())?;
    let store = zenny_core::config::ConfigStore::from_defaults(
        defaults,
        zenny_platform::app_data_dir().join("config.json"),
    );
    store.load().map_err(|error| error.to_string())?;
    serde_json::to_value(store.state()).map_err(|error| error.to_string())
}

/// The per-user data directory (config, history, models).
#[tauri::command]
fn app_data_directory() -> String {
    zenny_platform::app_data_dir().display().to_string()
}

fn focus_main_window(app: &tauri::AppHandle) {
    if let Some(window) = app.get_webview_window("main") {
        let _ = window.show();
        let _ = window.unminimize();
        let _ = window.set_focus();
    }
}

pub fn run() {
    tauri::Builder::default()        .plugin(tauri_plugin_single_instance::init(|app, _args, _cwd| {
            focus_main_window(app);
        }))
        .invoke_handler(tauri::generate_handler![app_state, app_data_directory])
        .setup(|app| {
            let show = MenuItem::with_id(app, "show", "Show Zenny", true, None::<&str>)?;
            let quit = MenuItem::with_id(app, "quit", "Quit", true, None::<&str>)?;
            let menu = Menu::with_items(app, &[&show, &quit])?;
            TrayIconBuilder::with_id("zenny-tray")
                .icon(tauri::image::Image::from_bytes(include_bytes!("../icons/tray.png"))?)
                .tooltip("Zenny")
                .menu(&menu)
                .show_menu_on_left_click(false)
                .on_menu_event(|app, event| match event.id().as_ref() {
                    "quit" => app.exit(0),
                    "show" => focus_main_window(app),
                    _ => {}
                })
                .on_tray_icon_event(|tray, event| {
                    if let TrayIconEvent::Click {
                        button: MouseButton::Left,
                        button_state: MouseButtonState::Up,
                        ..
                    } = event
                    {
                        focus_main_window(tray.app_handle());
                    }
                })
                .build(app)?;
            Ok(())
        })
        .run(tauri::generate_context!())
        .expect("error while running Zenny");
}

#[cfg(test)]
mod tests {
    use super::{app_data_directory, app_state};

    #[test]
    fn reads_the_application_state_through_zenny_core() {
        let state = app_state().expect("configuration loads");
        assert!(state.is_object());
        assert!(state.get("triggerHotkey").is_some());
    }

    #[test]
    fn resolves_the_data_directory() {
        assert!(!app_data_directory().is_empty());
    }
}
