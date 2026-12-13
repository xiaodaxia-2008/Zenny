#include "gnome_shortcuts.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <optional>
#include <string_view>

namespace zenny::core
{
namespace
{
constexpr char kApplicationSchema[] =
    "org.gnome.settings-daemon.global-shortcuts.application";
constexpr char kShortcutsPath[] =
    "/org/gnome/settings-daemon/global-shortcuts/";

std::string upper(std::string_view text)
{
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::toupper(character));
                   });
    return result;
}

std::string trim(std::string_view text)
{
    auto begin = text.begin();
    auto end = text.end();
    while (begin != end &&
           std::isspace(static_cast<unsigned char>(*begin)) != 0)
    {
        ++begin;
    }
    while (end != begin &&
           std::isspace(static_cast<unsigned char>(*(end - 1))) != 0)
    {
        --end;
    }
    return std::string(begin, end);
}

bool allDigits(std::string_view text)
{
    return !text.empty() &&
           std::all_of(text.begin(), text.end(), [](unsigned char character) {
               return std::isdigit(character) != 0;
           });
}

// Maps an app shortcut modifier to GTK's accelerator modifier syntax.
std::string gtkModifier(const std::string &name)
{
    if (name == "CTRL" || name == "CONTROL" || name == "LEFTCTRL" ||
        name == "RIGHTCTRL" || name == "LCTRL" || name == "RCTRL")
    {
        return "<Control>";
    }
    if (name == "ALT" || name == "LEFTALT" || name == "RIGHTALT" ||
        name == "ALTGR" || name == "LALT" || name == "RALT")
    {
        return "<Alt>";
    }
    if (name == "SHIFT" || name == "LEFTSHIFT" || name == "RIGHTSHIFT" ||
        name == "LSHIFT" || name == "RSHIFT")
    {
        return "<Shift>";
    }
    if (name == "WIN" || name == "META" || name == "SUPER" || name == "LOGO" ||
        name == "LEFTWIN" || name == "RIGHTWIN" || name == "LWIN" ||
        name == "RWIN")
    {
        return "<Super>";
    }
    return {};
}

std::optional<std::string> gtkKey(std::string_view text)
{
    const auto key = upper(text);
    static const std::map<std::string, std::string, std::less<>> names{
        {"SPACE", "space"},       {"ENTER", "Return"},
        {"RETURN", "Return"},     {"ESC", "Escape"},
        {"ESCAPE", "Escape"},     {"TAB", "Tab"},
        {"BACKSPACE", "BackSpace"}, {"DELETE", "Delete"},
        {"INSERT", "Insert"},     {"HOME", "Home"},
        {"END", "End"},           {"PAGEUP", "Page_Up"},
        {"PAGEDOWN", "Page_Down"}, {"UP", "Up"},
        {"DOWN", "Down"},         {"LEFT", "Left"},
        {"RIGHT", "Right"},       {"MENU", "Menu"},
        {"PAUSE", "Pause"},       {"PRINTSCREEN", "Print"},
        {"PRTSC", "Print"},       {"CAPSLOCK", "Caps_Lock"},
        {"NUMLOCK", "Num_Lock"},  {"SCROLLLOCK", "Scroll_Lock"},
    };
    if (const auto found = names.find(key); found != names.end()) {
        return found->second;
    }
    if (key.size() > 1 && key[0] == 'F' &&
        allDigits(std::string_view(key).substr(1)))
    {
        return key;
    }
    if (text.size() == 1) {
        const auto character = static_cast<unsigned char>(text[0]);
        if (std::isalnum(character) != 0 ||
            (std::ispunct(character) != 0 && text[0] != '+'))
        {
            return std::string(
                1, static_cast<char>(std::tolower(character)));
        }
    }
    return std::nullopt;
}

// App shortcut syntax ("Ctrl+Alt+Space") to GTK accelerator syntax
// ("<Control><Alt>space"), which is what the GNOME store holds.
std::optional<std::string> toAccelerator(std::string_view shortcut)
{
    std::string modifiers;
    std::optional<std::string> key;
    size_t start = 0;
    while (start <= shortcut.size()) {
        const auto end = shortcut.find('+', start);
        const auto part = trim(shortcut.substr(
            start, end == std::string_view::npos ? std::string_view::npos
                                                 : end - start));
        if (part.empty()) {
            return std::nullopt;
        }
        const auto name = upper(part);
        const auto modifier = gtkModifier(name);
        if (!modifier.empty()) {
            if (key) {
                return std::nullopt;
            }
            modifiers += modifier;
        }
        else {
            if (key) {
                return std::nullopt;
            }
            key = gtkKey(part);
            if (!key) {
                return std::nullopt;
            }
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    if (!key) {
        return std::nullopt;
    }
    return modifiers + *key;
}

} // namespace

bool GnomeShortcutStore::available()
{
    const char *desktop = std::getenv("XDG_CURRENT_DESKTOP");
    if (!desktop ||
        upper(desktop).find("GNOME") == std::string::npos)
    {
        return false;
    }
    auto *source = g_settings_schema_source_get_default();
    if (!source) {
        return false;
    }
    auto *schema = g_settings_schema_source_lookup(source, kApplicationSchema,
                                                   TRUE);
    if (!schema) {
        return false;
    }
    g_settings_schema_unref(schema);
    return true;
}

GnomeShortcutStore::GnomeShortcutStore(std::string appId)
    : m_appId(std::move(appId))
{
    const auto path = std::string(kShortcutsPath) + m_appId + '/';
    m_settings = g_settings_new_with_path(kApplicationSchema, path.c_str());
}

GnomeShortcutStore::~GnomeShortcutStore()
{
    if (m_settings) {
        g_object_unref(m_settings);
    }
}

bool GnomeShortcutStore::update(const std::string &shortcutId,
                                const std::string &shortcut)
{
    if (!m_settings) {
        return false;
    }
    std::optional<std::string> accelerator;
    if (!shortcut.empty()) {
        accelerator = toAccelerator(shortcut);
        if (!accelerator) {
            return false;
        }
    }
    auto *shortcuts = g_settings_get_value(m_settings, "shortcuts");
    if (!shortcuts) {
        return false;
    }
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE("a(sa{sv})"));
    bool found = false;
    GVariantIter iter;
    g_variant_iter_init(&iter, shortcuts);
    const char *id = nullptr;
    GVariant *properties = nullptr;
    while (g_variant_iter_next(&iter, "(&s@a{sv})", &id, &properties)) {
        if (shortcutId == id) {
            if (shortcut.empty()) {
                // The hotkey was cleared in the app: drop the store entry so
                // GNOME Settings stops listing a binding nothing uses.
                g_variant_unref(properties);
                found = true;
                continue;
            }
            GVariantDict dict;
            g_variant_dict_init(&dict, properties);
            const char *items[] = {accelerator->c_str(), nullptr};
            g_variant_dict_insert_value(
                &dict, "shortcuts", g_variant_new_strv(items, 1));
            g_variant_builder_add(&builder, "(s@a{sv})", id,
                                  g_variant_dict_end(&dict));
            g_variant_unref(properties);
            found = true;
        }
        else {
            g_variant_builder_add(&builder, "(s@a{sv})", id, properties);
        }
    }
    g_variant_unref(shortcuts);
    if (!found) {
        g_variant_builder_clear(&builder);
        return false;
    }
    auto *updated = g_variant_ref_sink(g_variant_builder_end(&builder));
    const bool stored =
        g_settings_set_value(m_settings, "shortcuts", updated);
    g_variant_unref(updated);
    g_settings_sync();
    return stored;
}

} // namespace zenny::core
