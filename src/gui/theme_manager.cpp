#include "theme_manager.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <string>
#include <string_view>

namespace zenny::gui
{
const std::vector<ThemePreset> &themePresets()
{
    static const std::vector<ThemePreset> kPresets = {
        {"raven_glass_dark", "玻璃质感 (深色)", R_LOOK_RAVEN_GLASS_DARK, true},
        {"raven_glass_light", "玻璃质感 (浅色)", R_LOOK_RAVEN_GLASS_LIGHT,
         true},
        {"liquid_glass_dark", "液态玻璃 Liquid Glass (深色)",
         R_LOOK_MACOS_GLASS_DARK, true},
        {"liquid_glass_light", "液态玻璃 Liquid Glass (浅色)",
         R_LOOK_MACOS_GLASS_LIGHT, true},
        {"native_dark", "系统原生 (深色)", R_LOOK_NATIVE_DARK, false},
        {"native_light", "系统原生 (浅色)", R_LOOK_NATIVE_LIGHT, false},
        {"windows_dark", "Windows 11 Fluent (深色)", R_LOOK_WINDOWS_DARK,
         false},
        {"windows_light", "Windows 11 Fluent (浅色)", R_LOOK_WINDOWS_LIGHT,
         false},
        {"raven_dark", "经典扁平 (深色)", R_LOOK_RAVEN_DARK, false},
        {"raven_light", "经典扁平 (浅色)", R_LOOK_RAVEN_LIGHT, false},
    };
    return kPresets;
}

int loadSavedThemeIndex(const std::filesystem::path &prefsPath)
{
    std::ifstream in(prefsPath);
    if (!in.is_open()) {
        return -1;
    }
    std::string id;
    std::getline(in, id);
    const auto &presets = themePresets();
    for (int i = 0; i < static_cast<int>(presets.size()); ++i) {
        if (id == presets[static_cast<size_t>(i)].id) {
            return i;
        }
    }
    return -1;
}

int resolveStartupTheme(int savedIndex, int systemDark)
{
    const auto &presets = themePresets();
    const bool valid =
        savedIndex >= 0 && savedIndex < static_cast<int>(presets.size());
    // No choice yet, or the Liquid Glass family: its dark or light variant
    // follows the system mode when the platform tells it.
    const bool liquidGlass =
        !valid || std::string_view(presets[static_cast<size_t>(savedIndex)].id)
                      .starts_with("liquid_glass");
    if (liquidGlass && systemDark >= 0) {
        const std::string_view wanted =
            systemDark ? "liquid_glass_dark" : "liquid_glass_light";
        for (int i = 0; i < static_cast<int>(presets.size()); ++i) {
            if (wanted == presets[static_cast<size_t>(i)].id) {
                return i;
            }
        }
    }
    return valid ? savedIndex : 0; // Default to Raven Glass Dark
}

void saveThemeIndex(const std::filesystem::path &prefsPath, int index)
{
    const auto &presets = themePresets();
    if (index < 0 || index >= static_cast<int>(presets.size())) {
        return;
    }
    std::error_code ec;
    std::filesystem::create_directories(prefsPath.parent_path(), ec);
    std::ofstream out(prefsPath, std::ios::trunc);
    if (out.is_open()) {
        out << presets[static_cast<size_t>(index)].id << '\n';
    }
}

float clampUiScale(float scale)
{
    if (!(scale > 0.0f)) {
        return 1.0f;
    }
    const float clamped = std::clamp(scale, 0.75f, 1.75f);
    return std::round(clamped * 20.0f) / 20.0f;
}

float loadSavedUiScale(const std::filesystem::path &prefsPath)
{
    std::ifstream in(prefsPath);
    if (!in.is_open()) {
        return 1.0f;
    }
    float value = 1.0f;
    if (!(in >> value)) {
        return 1.0f;
    }
    return clampUiScale(value);
}

void saveUiScale(const std::filesystem::path &prefsPath, float scale)
{
    std::error_code ec;
    std::filesystem::create_directories(prefsPath.parent_path(), ec);
    std::ofstream out(prefsPath, std::ios::trunc);
    if (out.is_open()) {
        out << clampUiScale(scale) << '\n';
    }
}

void applyTheme(int index, Rid sidebarBorder, Rid headerBorder,
                Rid windowSurface)
{
    const auto &presets = themePresets();
    const int clamped =
        std::clamp(index, 0, static_cast<int>(presets.size()) - 1);
    const auto &preset = presets[static_cast<size_t>(clamped)];
    Rlook_set(preset.look);

    float pr = 0.0f, pg = 0.0f, pb = 0.0f, pa = 1.0f;
    Rtheme_get_color(R_COLOR_PANEL, &pr, &pg, &pb, &pa);
    float br = 0.0f, bg = 0.0f, bb = 0.0f, ba = 1.0f;
    Rtheme_get_color(R_COLOR_BORDER, &br, &bg, &bb, &ba);

    if (windowSurface != R_INVALID_ID) {
        float wr = 0.0f, wg = 0.0f, wb = 0.0f, wa = 1.0f;
        Rtheme_get_color(R_COLOR_WINDOW, &wr, &wg, &wb, &wa);
        Rborder_set_material(windowSurface, R_MATERIAL_SOLID);
        Rborder_set_background(windowSurface, wr, wg, wb, 1.0f);
    }

    const auto styleChrome = [&](Rid border) {
        if (border == R_INVALID_ID) {
            return;
        }
        Rborder_set_corner_radius(border, 8.0f, 8.0f, 8.0f, 8.0f);
        Rborder_set_material(border, preset.isGlass ? R_MATERIAL_GLASS
                                                    : R_MATERIAL_SOLID);
        Rborder_set_background(border, pr, pg, pb,
                               preset.isGlass ? 0.55f : 0.96f);
        Rborder_set_outline(border, 1.0f, br, bg, bb, ba * 0.65f);
    };
    styleChrome(sidebarBorder);
    if (headerBorder != R_INVALID_ID) {
        // The header keeps only the window title and the caption buttons: no
        // card background, outline, or rounding of its own.
        Rborder_set_material(headerBorder, R_MATERIAL_SOLID);
        Rborder_set_background(headerBorder, 0.0f, 0.0f, 0.0f, 0.0f);
        Rborder_set_outline(headerBorder, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    }
}

void styleThemeCard(Rid border, float solidOpacity)
{
    if (border == R_INVALID_ID) {
        return;
    }
    float pr = 0.0f, pg = 0.0f, pb = 0.0f, pa = 1.0f;
    Rtheme_get_color(R_COLOR_PANEL, &pr, &pg, &pb, &pa);
    const RMaterial mat = Rtheme_get_material();
    Rborder_set_material(border, mat);
    Rborder_set_background(border, pr, pg, pb,
                           mat == R_MATERIAL_GLASS ? 0.65f : solidOpacity);

    float br = 0.0f, bg = 0.0f, bb = 0.0f, ba = 1.0f;
    Rtheme_get_color(R_COLOR_BORDER, &br, &bg, &bb, &ba);
    Rborder_set_outline(border, 1.0f, br, bg, bb, ba * 0.65f);
}

void styleMutedLabel(Rid label)
{
    if (label == R_INVALID_ID) {
        return;
    }
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
    Rtheme_get_color(R_COLOR_TEXT_DISABLED, &r, &g, &b, &a);
    Rlabel_set_color(label, r, g, b, 1.0f);
}
} // namespace zenny::gui
