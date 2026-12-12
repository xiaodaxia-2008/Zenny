#include "../clipboard.h"

#include "../../core/desktop_text_input.h"

#include <gio/gio.h>
#include <spdlog/spdlog.h>

#include <string>

namespace zenny::gui
{
void setClipboardTextPlatformFallback(std::string_view text)
{
    const auto copied = zenny::core::copyTextToDesktopClipboard(text);
    if (!copied) {
        spdlog::error("[clipboard] X11 fallback failed: {}", copied.error());
    }
    else {
        spdlog::info("[clipboard] Recognition result copied");
    }

    GError *error = nullptr;
    GDBusConnection *connection =
        g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!connection) {
        g_clear_error(&error);
        return;
    }
    const std::string terminated(text);
    GVariant *reply = g_dbus_connection_call_sync(
        connection, "org.kde.klipper", "/klipper",
        "org.kde.klipper.klipper", "setClipboardContents",
        g_variant_new("(s)", terminated.c_str()), G_VARIANT_TYPE("()"),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 250, nullptr, &error);
    if (reply) {
        g_variant_unref(reply);
    }
    g_clear_error(&error);
    g_object_unref(connection);
}
} // namespace zenny::gui
