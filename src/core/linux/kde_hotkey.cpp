#include "desktop_hotkey_backends.h"

#include "../executable_path.h"

#include <gio/gio.h>

#include <atomic>
#include <chrono>
#include <future>
#include <sstream>
#include <thread>

namespace zenny::core
{
namespace
{
constexpr char kKWinService[] = "org.kde.KWin";
constexpr char kManagerPath[] = "/kglobalaccel";
constexpr char kManagerInterface[] = "org.kde.KGlobalAccel";
constexpr char kComponentInterface[] = "org.kde.kglobalaccel.Component";

std::optional<int> qtShortcut(std::string_view shortcut)
{
    int key = 0;
    std::istringstream input{std::string(shortcut)};
    std::string part;
    while (std::getline(input, part, '+')) {
        part.erase(std::remove_if(part.begin(), part.end(), [](unsigned char c) {
                       return std::isspace(c);
                   }),
                   part.end());
        std::transform(part.begin(), part.end(), part.begin(),
                       [](unsigned char c) {
                           return static_cast<char>(std::toupper(c));
                       });
        if (part == "CTRL" || part == "CONTROL") {
            key |= 0x04000000;
        }
        else if (part == "ALT") {
            key |= 0x08000000;
        }
        else if (part == "SHIFT") {
            key |= 0x02000000;
        }
        else if (part == "WIN" || part == "META" || part == "SUPER") {
            key |= 0x10000000;
        }
        else if (part == "SPACE" || part == "空格") {
            key |= 0x20;
        }
        else if (part == "ENTER" || part == "RETURN" || part == "回车") {
            key |= 0x01000004;
        }
        else if (part == "ESC" || part == "ESCAPE" || part == "退出") {
            key |= 0x01000000;
        }
        else if (part == "BACKSPACE" || part == "退格") {
            key |= 0x01000003;
        }
        else if (part.size() == 1 &&
                 std::isalnum(static_cast<unsigned char>(part.front())))
        {
            key |= part.front();
        }
        else {
            return std::nullopt;
        }
    }
    return key ? std::optional(key) : std::nullopt;
}

struct ExistingShortcut
{
    bool found = false;
    bool matches = false;
    std::string legacyId;
};

ExistingShortcut inspectShortcuts(GVariant *reply, std::string_view id,
                                  std::string_view legacyId,
                                  std::string_view description, int key)
{
    ExistingShortcut result;
    GVariantIter *items = nullptr;
    g_variant_get(reply, "(a(ssssssaiai))", &items);
    const char *itemId = nullptr;
    const char *itemDescription = nullptr;
    const char *componentUnique = nullptr;
    const char *componentFriendly = nullptr;
    const char *contextUnique = nullptr;
    const char *contextFriendly = nullptr;
    GVariant *keys = nullptr;
    GVariant *defaultKeys = nullptr;
    while (g_variant_iter_next(items, "(&s&s&s&s&s&s@ai@ai)", &itemId,
                               &itemDescription, &componentUnique,
                               &componentFriendly, &contextUnique,
                               &contextFriendly, &keys, &defaultKeys))
    {
        if (itemId && id == itemId) {
            result.found = true;
            int registeredKey = 0;
            if (g_variant_n_children(keys) > 0) {
                g_variant_get_child(keys, 0, "i", &registeredKey);
            }
            result.matches = itemDescription && description == itemDescription &&
                             registeredKey == key;
        }
        else if (itemId && legacyId == itemId) {
            result.legacyId = itemId;
        }
        g_variant_unref(keys);
        g_variant_unref(defaultKeys);
    }
    g_variant_iter_free(items);
    return result;
}

void unregisterShortcut(GDBusConnection *connection,
                        std::string_view component, std::string_view id)
{
    if (component.empty() || id.empty()) {
        return;
    }
    GError *error = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        connection, kKWinService, kManagerPath, kManagerInterface,
        "unregister",
        g_variant_new("(ss)", std::string(component).c_str(),
                      std::string(id).c_str()),
        G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, &error);
    if (reply) {
        g_variant_unref(reply);
    }
    g_clear_error(&error);
}

GVariant *actionParameters(std::string_view component, std::string_view id,
                           std::string_view description)
{
    GVariantBuilder action;
    g_variant_builder_init(&action, G_VARIANT_TYPE("as"));
    g_variant_builder_add(&action, "s", std::string(component).c_str());
    g_variant_builder_add(&action, "s", std::string(id).c_str());
    g_variant_builder_add(&action, "s", "ZenVox");
    g_variant_builder_add(&action, "s", std::string(description).c_str());
    return g_variant_new("(@as)", g_variant_builder_end(&action));
}

bool setShortcutActive(GDBusConnection *connection,
                       std::string_view component, std::string_view id,
                       std::string_view description, int key, bool active)
{
    GError *error = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        connection, kKWinService, kManagerPath, kManagerInterface,
        active ? "doRegister" : "setInactive",
        actionParameters(component, id, description), G_VARIANT_TYPE("()"),
        G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, &error);
    const bool succeeded = reply != nullptr;
    if (reply) {
        g_variant_unref(reply);
    }
    g_clear_error(&error);
    if (!succeeded || !active) {
        return succeeded;
    }

    GVariantBuilder keys;
    g_variant_builder_init(&keys, G_VARIANT_TYPE("ai"));
    g_variant_builder_add(&keys, "i", key);
    GVariantBuilder action;
    g_variant_builder_init(&action, G_VARIANT_TYPE("as"));
    g_variant_builder_add(&action, "s", std::string(component).c_str());
    g_variant_builder_add(&action, "s", std::string(id).c_str());
    g_variant_builder_add(&action, "s", "ZenVox");
    g_variant_builder_add(&action, "s", std::string(description).c_str());
    reply = g_dbus_connection_call_sync(
        connection, kKWinService, kManagerPath, kManagerInterface,
        "setShortcut",
        g_variant_new("(@as@aiu)", g_variant_builder_end(&action),
                      g_variant_builder_end(&keys), 2u),
        G_VARIANT_TYPE("(ai)"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, &error);
    const bool markedPresent = reply != nullptr;
    if (reply) {
        g_variant_unref(reply);
    }
    g_clear_error(&error);
    return markedPresent;
}

class KdeExistingHotkey final : public DesktopHotkey
{
public:
    ~KdeExistingHotkey() override
    {
        stop();
    }

    std::expected<void, std::string>
    start(const std::string &shortcut, std::function<void()> callback,
          std::string id, std::string description) override
    {
        stop();
        if (!callback || id.empty() || description.empty()) {
            return std::unexpected("KDE shortcut metadata is missing");
        }
        const auto key = qtShortcut(shortcut);
        if (!key) {
            return std::unexpected("KDE shortcut cannot be reused");
        }
        std::promise<std::expected<void, std::string>> ready;
        auto result = ready.get_future();
        m_running = true;
        m_thread = std::thread(
            [this, shortcut, id = std::move(id),
             description = std::move(description), callback = std::move(callback),
             key = *key, ready = std::move(ready)]() mutable {
                run(shortcut, std::move(id), std::move(description),
                    std::move(callback), key, std::move(ready));
            });
        auto started = result.get();
        if (!started && m_thread.joinable()) {
            m_thread.join();
        }
        return started;
    }

    void stop() override
    {
        m_running = false;
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

private:
    static void pressed(GDBusConnection *, const gchar *, const gchar *,
                        const gchar *, const gchar *, GVariant *parameters,
                        gpointer userData)
    {
        auto &self = *static_cast<KdeExistingHotkey *>(userData);
        const char *component = nullptr;
        const char *id = nullptr;
        std::int64_t timestamp = 0;
        g_variant_get(parameters, "(&s&sx)", &component, &id, &timestamp);
        if (self.m_running && id && self.m_id == id && self.m_callback) {
            self.m_callback();
        }
    }

    void run(std::string shortcut, std::string id, std::string description,
             std::function<void()> callback, int key,
             std::promise<std::expected<void, std::string>> ready)
    {
        GMainContext *context = g_main_context_new();
        g_main_context_push_thread_default(context);
        GError *error = nullptr;
        GDBusConnection *connection =
            g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
        if (!connection) {
            const std::string message =
                error && error->message ? error->message
                                        : "KDE shortcut service is unavailable";
            g_clear_error(&error);
            ready.set_value(std::unexpected(message));
            finish(context, nullptr);
            return;
        }
        const auto executable = executablePath();
        const std::string component =
            executable ? executable->string() : std::string{};
        GVariant *componentReply = g_dbus_connection_call_sync(
            connection, kKWinService, kManagerPath, kManagerInterface,
            "getComponent", g_variant_new("(s)", component.c_str()),
            G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr,
            &error);
        if (!componentReply) {
            g_clear_error(&error);
            ready.set_value(
                std::unexpected("KDE shortcut is not registered"));
            finish(context, connection);
            return;
        }
        const char *pathValue = nullptr;
        g_variant_get(componentReply, "(&o)", &pathValue);
        const std::string componentPath = pathValue ? pathValue : "";
        g_variant_unref(componentReply);

        GVariant *infoReply = g_dbus_connection_call_sync(
            connection, kKWinService, componentPath.c_str(),
            kComponentInterface, "allShortcutInfos", nullptr,
            G_VARIANT_TYPE("(a(ssssssaiai))"), G_DBUS_CALL_FLAGS_NONE, 1000,
            nullptr, &error);
        if (!infoReply) {
            g_clear_error(&error);
            ready.set_value(
                std::unexpected("KDE shortcuts could not be inspected"));
            finish(context, connection);
            return;
        }
        const auto inspected = inspectShortcuts(
            infoReply, id, portalShortcutId(shortcut), description, key);
        g_variant_unref(infoReply);
        if (!inspected.matches) {
            if (inspected.found) {
                unregisterShortcut(connection, component, id);
            }
            if (!inspected.legacyId.empty()) {
                unregisterShortcut(connection, component,
                                   inspected.legacyId);
            }
            ready.set_value(
                std::unexpected("KDE shortcut must be registered"));
            finish(context, connection);
            return;
        }

        if (!setShortcutActive(connection, component, id, description, key,
                               true))
        {
            ready.set_value(
                std::unexpected("KDE shortcut could not be activated"));
            finish(context, connection);
            return;
        }

        m_id = std::move(id);
        m_component = component;
        m_description = std::move(description);
        m_callback = std::move(callback);
        const auto subscription = g_dbus_connection_signal_subscribe(
            connection, kKWinService, kComponentInterface,
            "globalShortcutPressed", componentPath.c_str(), nullptr,
            G_DBUS_SIGNAL_FLAGS_NONE, pressed, this, nullptr);
        ready.set_value({});
        while (m_running) {
            g_main_context_iteration(context, FALSE);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        g_dbus_connection_signal_unsubscribe(connection, subscription);
        (void)setShortcutActive(connection, m_component, m_id, m_description,
                                0, false);
        m_callback = {};
        m_id.clear();
        m_component.clear();
        m_description.clear();
        finish(context, connection);
    }

    void finish(GMainContext *context, GDBusConnection *connection)
    {
        if (connection) {
            g_object_unref(connection);
        }
        g_main_context_pop_thread_default(context);
        g_main_context_unref(context);
        m_running = false;
    }

    std::atomic_bool m_running = false;
    std::thread m_thread;
    std::string m_id;
    std::string m_component;
    std::string m_description;
    std::function<void()> m_callback;
};

class KdePortalHotkey final : public DesktopHotkey
{
public:
    std::expected<void, std::string>
    start(const std::string &shortcut, std::function<void()> callback,
          std::string id, std::string description) override
    {
        stop();
        m_active = std::make_unique<KdeExistingHotkey>();
        auto reused = m_active->start(shortcut, callback, id, description);
        if (reused) {
            return {};
        }
        m_active = createPortalHotkey();
        return m_active->start(shortcut, std::move(callback), std::move(id),
                               std::move(description));
    }

    void stop() override
    {
        if (m_active) {
            m_active->stop();
            m_active.reset();
        }
    }

    std::expected<void, std::string> commit() override
    {
        return m_active ? m_active->commit()
                        : std::expected<void, std::string>{};
    }

private:
    std::unique_ptr<DesktopHotkey> m_active;
};
} // namespace

std::unique_ptr<DesktopHotkey> createKdePortalHotkey()
{
    return std::make_unique<KdePortalHotkey>();
}
} // namespace zenny::core
