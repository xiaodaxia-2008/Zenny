#pragma once

#include <Raven.h>

#include <filesystem>
#include <vector>

namespace zenny::gui
{
struct ThemePreset
{
    const char *id = "";
    const char *label = "";
    RLook look = R_LOOK_NATIVE_DARK;
    bool isGlass = false;
};

const std::vector<ThemePreset> &themePresets();
// -1 when no theme was saved (or the saved one no longer exists).
int loadSavedThemeIndex(const std::filesystem::path &prefsPath);
// The theme to start with: the saved one, or the Liquid Glass variant (dark
// or light) that matches the system when nothing was chosen yet or the saved
// theme is Liquid Glass. systemDark: 1 dark, 0 light, -1 unknown.
int resolveStartupTheme(int savedIndex, int systemDark);
void saveThemeIndex(const std::filesystem::path &prefsPath, int index);
float clampUiScale(float scale);
float loadSavedUiScale(const std::filesystem::path &prefsPath);
void saveUiScale(const std::filesystem::path &prefsPath, float scale);
void applyTheme(int index, Rid sidebarBorder = R_INVALID_ID,
                Rid headerBorder = R_INVALID_ID,
                Rid windowSurface = R_INVALID_ID);

void styleThemeCard(Rid border, float solidOpacity = 0.95f);
void styleMutedLabel(Rid label);
} // namespace zenny::gui
