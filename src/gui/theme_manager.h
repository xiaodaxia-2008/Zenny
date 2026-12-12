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
int loadSavedThemeIndex(const std::filesystem::path &prefsPath);
void saveThemeIndex(const std::filesystem::path &prefsPath, int index);
void applyTheme(int index, Rid sidebarBorder = R_INVALID_ID,
                Rid headerBorder = R_INVALID_ID,
                Rid windowSurface = R_INVALID_ID);

void styleThemeCard(Rid border);
void styleMutedLabel(Rid label);
} // namespace zenny::gui
