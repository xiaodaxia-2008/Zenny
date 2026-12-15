#include "../window_activation.h"

#include "xdg-activation-v1-client-protocol.h"

#include <wayland-client.h>

#include <algorithm>
#include <cstring>
#include <string>

namespace zenny::gui
{
namespace
{
struct ActivationRegistry
{
    xdg_activation_v1 *activation = nullptr;
};

void registryGlobal(void *data, wl_registry *registry, uint32_t name,
                    const char *interface, uint32_t version)
{
    auto &state = *static_cast<ActivationRegistry *>(data);
    if (std::strcmp(interface, xdg_activation_v1_interface.name) == 0) {
        state.activation = static_cast<xdg_activation_v1 *>(
            wl_registry_bind(registry, name, &xdg_activation_v1_interface,
                             std::min(version, 1U)));
    }
}

void registryGlobalRemove(void *, wl_registry *, uint32_t)
{
}

constexpr wl_registry_listener kRegistryListener = {
    .global = registryGlobal,
    .global_remove = registryGlobalRemove,
};
} // namespace

void activateWindow(Rid window, std::string_view token)
{
    Rwindow_show(window);
    Rwindow_focus(window);
    if (token.empty()) {
        return;
    }

    RNativeWindow native{};
    if (!Rwindow_get_native_handle(window, &native) ||
        native.system != R_WINDOW_SYSTEM_WAYLAND || !native.display ||
        native.window == 0)
    {
        return;
    }

    auto *display = static_cast<wl_display *>(native.display);
    auto *surface = reinterpret_cast<wl_surface *>(native.window);
    auto *registry = wl_display_get_registry(display);
    if (!registry) {
        return;
    }

    ActivationRegistry state;
    wl_registry_add_listener(registry, &kRegistryListener, &state);
    if (wl_display_roundtrip(display) >= 0 && state.activation) {
        const std::string tokenString(token);
        xdg_activation_v1_activate(state.activation, tokenString.c_str(),
                                   surface);
        wl_display_flush(display);
        xdg_activation_v1_destroy(state.activation);
    }
    wl_registry_destroy(registry);
}

void allowActivationForwarding()
{
    // The activation token carries the right to the front: nothing to grant.
}
} // namespace zenny::gui
