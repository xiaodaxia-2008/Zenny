#include "desktop_hotkey_backends.h"
#include "gnome_shortcuts.h"

#include <gio/gio.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <vector>

namespace zenny::core
{
namespace
{
constexpr char kPortalName[] = "org.freedesktop.portal.Desktop";
constexpr char kPortalPath[] = "/org/freedesktop/portal/desktop";
constexpr char kShortcutsInterface[] = "org.freedesktop.portal.GlobalShortcuts";
constexpr char kRegistryInterface[] = "org.freedesktop.host.portal.Registry";
constexpr char kAppId[] = "com.myshawn.zenvox";

void registerHostApplication(GDBusConnection *connection)
{
    GVariantBuilder options;
    g_variant_builder_init(&options, G_VARIANT_TYPE("a{sv}"));
    GError *error = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        connection, kPortalName, kPortalPath, kRegistryInterface, "Register",
        g_variant_new("(s@a{sv})", kAppId,
                      g_variant_builder_end(&options)),
        G_VARIANT_TYPE("()"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, &error);
    if (reply) {
        g_variant_unref(reply);
    }
    g_clear_error(&error);
}

std::string portalTrigger(const std::string &shortcut)
{
    std::istringstream input(shortcut);
    std::string part;
    std::string result;
    while (std::getline(input, part, '+')) {
        part.erase(
            std::remove_if(part.begin(), part.end(),
                           [](unsigned char c) { return std::isspace(c); }),
            part.end());
        std::string upper = part;
        std::transform(
            upper.begin(), upper.end(), upper.begin(),
            [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        if (upper == "CTRL" || upper == "CONTROL") {
            part = "CTRL";
        }
        else if (upper == "ALT") {
            part = "ALT";
        }
        else if (upper == "SHIFT") {
            part = "SHIFT";
        }
        else if (upper == "WIN" || upper == "META" || upper == "SUPER") {
            part = "LOGO";
        }
        else if (upper == "SPACE" || upper == "空格") {
            part = "space";
        }
        else if (upper == "ENTER" || upper == "RETURN" || upper == "回车") {
            part = "Return";
        }
        else if (upper == "ESC" || upper == "ESCAPE" || upper == "退出") {
            part = "Escape";
        }
        else if (upper == "BACKSPACE" || upper == "退格") {
            part = "BackSpace";
        }
        else if (part.size() == 1) {
            part[0] = static_cast<char>(
                std::tolower(static_cast<unsigned char>(part[0])));
        }
        if (part.empty()) {
            return {};
        }
        if (!result.empty()) {
            result += '+';
        }
        result += part;
    }
    return result;
}

std::string shortcutId(std::string_view trigger)
{
    std::string id = "zenny_";
    for (const unsigned char character : trigger) {
        if (std::isalnum(character)) {
            id += static_cast<char>(std::tolower(character));
        }
        else if (id.back() != '_') {
            id += '_';
        }
    }
    return id;
}

struct RequestState
{
    bool done = false;
    unsigned response = 2;
    GVariant *results = nullptr;
    std::string expectedPath;

    RequestState() = default;
    RequestState(const RequestState &) = delete;
    RequestState &operator=(const RequestState &) = delete;

    RequestState(RequestState &&other) noexcept
        : done(other.done), response(other.response), results(other.results),
          expectedPath(std::move(other.expectedPath))
    {
        other.results = nullptr;
    }

    RequestState &operator=(RequestState &&) = delete;

    ~RequestState()
    {
        if (results) {
            g_variant_unref(results);
        }
    }
};

void requestResponse(GDBusConnection *, const gchar *, const gchar *objectPath,
                     const gchar *, const gchar *, GVariant *parameters,
                     gpointer userData)
{
    auto &state = *static_cast<RequestState *>(userData);
    if (state.expectedPath != objectPath) {
        return;
    }
    g_variant_get(parameters, "(u@a{sv})", &state.response, &state.results);
    state.done = true;
}

struct PortalEntry
{
    std::string trigger;
    std::string id;
    std::string description;
    std::function<void()> callback;
};

class PortalHotkeyManager
{
public:
    ~PortalHotkeyManager()
    {
        stopWorker();
    }

    std::expected<void, std::string> registerHotkey(
        const void *owner, std::string trigger, std::string id,
        std::string description, std::function<void()> callback)
    {
        std::lock_guard lock(m_mutex);
        if (id.empty()) {
            id = shortcutId(trigger);
        }
        for (const auto &[candidateOwner, entry] : m_entries) {
            if (candidateOwner != owner && entry.id == id) {
                return std::unexpected(
                    "Wayland global shortcut is already registered");
            }
        }
        m_entries[owner] = {
            .trigger = std::move(trigger),
            .id = std::move(id),
            .description = std::move(description),
            .callback = std::move(callback),
        };
        m_dirty = true;
        return {};
    }

    void unregisterHotkey(const void *owner)
    {
        std::lock_guard lock(m_mutex);
        if (!m_entries.contains(owner)) {
            return;
        }
        m_entries.erase(owner);
        m_dirty = true;
    }

    std::expected<void, std::string> commit()
    {
        std::lock_guard lock(m_mutex);
        if (!m_dirty) {
            return {};
        }
        m_dirty = false;
        const bool hadSession = stopWorker();
        if (hadSession) {
            // The desktop releases the closed session's accelerators
            // asynchronously. Binding the fresh session immediately can race
            // that release and Mutter then refuses the grabs of keys that did
            // not change, leaving them dead until the next restart. Give the
            // desktop a moment to finish the release first.
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        return m_entries.empty() ? std::expected<void, std::string>{}
                                 : startWorker();
    }

    // GNOME keeps its own copy of global shortcut bindings in the same store
    // that GNOME Settings edits, so a hotkey saved in the app can be pushed
    // there and the system settings show the same keys.
    bool syncsDesktopBindings() const
    {
        static const bool supported = GnomeShortcutStore::available();
        return supported;
    }

    bool setDesktopBinding(const std::string &id, const std::string &shortcut)
    {
        return syncsDesktopBindings() && store().update(id, shortcut);
    }

private:
    GnomeShortcutStore &store()
    {
        std::lock_guard lock(m_storeMutex);
        if (!m_store) {
            m_store = std::make_unique<GnomeShortcutStore>(kAppId);
        }
        return *m_store;
    }

    struct Command
    {
        std::vector<PortalEntry> entries;
        std::promise<std::expected<void, std::string>> completed;
    };

    static void activated(GDBusConnection *, const gchar *, const gchar *,
                          const gchar *, const gchar *, GVariant *parameters,
                          gpointer userData)
    {
        auto &self = *static_cast<PortalHotkeyManager *>(userData);
        const char *session = nullptr;
        const char *id = nullptr;
        std::uint64_t timestamp = 0;
        GVariant *options = nullptr;
        g_variant_get(parameters, "(&o&st@a{sv})", &session, &id, &timestamp,
                      &options);
        if (options) {
            g_variant_unref(options);
        }
        if (!self.m_running || self.m_session != session) {
            return;
        }
        const auto callback = self.m_callbacks.find(id);
        if (callback != self.m_callbacks.end() && callback->second) {
            callback->second();
        }
    }

    std::expected<RequestState, std::string>
    callRequest(GDBusConnection *connection, const char *method,
                GVariant *parameters)
    {
        RequestState state;
        const auto subscription = g_dbus_connection_signal_subscribe(
            connection, kPortalName, "org.freedesktop.portal.Request",
            "Response", nullptr, nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
            requestResponse, &state, nullptr);
        GError *error = nullptr;
        GVariant *reply = g_dbus_connection_call_sync(
            connection, kPortalName, kPortalPath, kShortcutsInterface, method,
            parameters, G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, -1,
            nullptr, &error);
        if (!reply) {
            g_dbus_connection_signal_unsubscribe(connection, subscription);
            std::string message = error && error->message
                                      ? error->message
                                      : "desktop portal request failed";
            g_clear_error(&error);
            return std::unexpected(std::move(message));
        }
        const char *requestPath = nullptr;
        g_variant_get(reply, "(&o)", &requestPath);
        state.expectedPath = requestPath;
        g_variant_unref(reply);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::minutes(5);
        while (m_running && !state.done &&
               std::chrono::steady_clock::now() < deadline)
        {
            g_main_context_iteration(m_context, FALSE);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        g_dbus_connection_signal_unsubscribe(connection, subscription);
        if (!state.done) {
            return std::unexpected(std::string("Wayland ") + method +
                                   " request timed out");
        }
        bool shortcutsWereBound = false;
        if (state.response == 2 && std::string_view(method) == "BindShortcuts" &&
            state.results)
        {
            GVariant *shortcuts = g_variant_lookup_value(
                state.results, "shortcuts", G_VARIANT_TYPE("a(sa{sv})"));
            shortcutsWereBound =
                shortcuts && g_variant_n_children(shortcuts) > 0;
            if (shortcuts) {
                g_variant_unref(shortcuts);
            }
        }
        if (state.response != 0 && !shortcutsWereBound) {
            std::string message = std::string("Wayland ") + method;
            message += state.response == 1 ? " was denied" : " failed";
            message += " (response " + std::to_string(state.response) + ')';
            if (state.results) {
                gchar *printed = g_variant_print(state.results, TRUE);
                if (printed) {
                    message += ": ";
                    message += printed;
                    g_free(printed);
                }
            }
            return std::unexpected(std::move(message));
        }
        return state;
    }

    std::expected<void, std::string> startWorker()
    {
        if (m_entries.empty()) {
            return {};
        }
        auto entries = entrySnapshot();
        std::promise<std::expected<void, std::string>> started;
        auto ready = started.get_future();
        m_running = true;
        m_thread = std::thread(
            [this, entries = std::move(entries),
             started = std::move(started)]() mutable {
                run(std::move(entries), std::move(started));
            });
        auto result = ready.get();
        if (!result && m_thread.joinable()) {
            m_thread.join();
        }
        return result;
    }

    std::vector<PortalEntry> entrySnapshot() const
    {
        std::vector<PortalEntry> entries;
        entries.reserve(m_entries.size());
        for (const auto &[owner, entry] : m_entries) {
            entries.push_back(entry);
        }
        return entries;
    }

    std::expected<void, std::string> submitCommand(Command command)
    {
        auto completed = command.completed.get_future();
        {
            std::lock_guard lock(m_commandMutex);
            m_commands.push_back(std::make_unique<Command>(std::move(command)));
        }
        m_commandCondition.notify_one();
        return completed.get();
    }

    bool stopWorker()
    {
        const bool hadSession = !m_session.empty();
        m_running = false;
        m_commandCondition.notify_one();
        if (m_thread.joinable()) {
            m_thread.join();
        }
        return hadSession;
    }

    std::expected<void, std::string>
    bindEntries(GDBusConnection *connection,
                const std::vector<PortalEntry> &entries)
    {
        GVariantBuilder shortcuts;
        g_variant_builder_init(&shortcuts, G_VARIANT_TYPE("a(sa{sv})"));
        for (const auto &entry : entries) {
            GVariantBuilder properties;
            g_variant_builder_init(&properties, G_VARIANT_TYPE("a{sv}"));
            g_variant_builder_add(
                &properties, "{sv}", "description",
                g_variant_new_string(entry.description.empty()
                                         ? "Activate ZenVox voice input"
                                         : entry.description.c_str()));
            g_variant_builder_add(
                &properties, "{sv}", "preferred_trigger",
                g_variant_new_string(entry.trigger.c_str()));
            g_variant_builder_add(&shortcuts, "(s@a{sv})", entry.id.c_str(),
                                  g_variant_builder_end(&properties));
        }
        const auto number = ++m_sequence;
        GVariantBuilder bindOptions;
        g_variant_builder_init(&bindOptions, G_VARIANT_TYPE("a{sv}"));
        const std::string bindToken = "zenny_bind_" + std::to_string(number);
        g_variant_builder_add(&bindOptions, "{sv}", "handle_token",
                              g_variant_new_string(bindToken.c_str()));
        auto bound = callRequest(
            connection, "BindShortcuts",
            g_variant_new("(o@a(sa{sv})s@a{sv})", m_session.c_str(),
                          g_variant_builder_end(&shortcuts), "",
                          g_variant_builder_end(&bindOptions)));
        if (!bound) {
            return std::unexpected(bound.error());
        }
        return {};
    }

    void processCommands(GDBusConnection *connection)
    {
        std::deque<std::unique_ptr<Command>> commands;
        {
            std::lock_guard lock(m_commandMutex);
            commands.swap(m_commands);
        }
        for (auto &command : commands) {
            auto result = bindEntries(connection, command->entries);
            if (result) {
                m_callbacks.clear();
                for (auto &entry : command->entries) {
                    m_callbacks[entry.id] = std::move(entry.callback);
                }
            }
            command->completed.set_value(std::move(result));
        }
    }

    void run(std::vector<PortalEntry> entries,
             std::promise<std::expected<void, std::string>> started)
    {
        m_context = g_main_context_new();
        g_main_context_push_thread_default(m_context);
        GError *error = nullptr;
        GDBusConnection *connection =
            g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
        if (!connection) {
            std::string message = error && error->message
                                      ? error->message
                                      : "cannot connect to the session bus";
            g_clear_error(&error);
            started.set_value(std::unexpected(std::move(message)));
            finish(nullptr);
            return;
        }
        registerHostApplication(connection);

        const auto number = ++m_sequence;
        const std::string requestToken =
            "zenny_create_" + std::to_string(number);
        const std::string sessionToken =
            "zenny_session_" + std::to_string(number);
        GVariantBuilder createOptions;
        g_variant_builder_init(&createOptions, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&createOptions, "{sv}", "handle_token",
                              g_variant_new_string(requestToken.c_str()));
        g_variant_builder_add(&createOptions, "{sv}", "session_handle_token",
                              g_variant_new_string(sessionToken.c_str()));
        auto created = callRequest(
            connection, "CreateSession",
            g_variant_new("(@a{sv})", g_variant_builder_end(&createOptions)));
        if (!created) {
            started.set_value(std::unexpected(created.error()));
            finish(connection);
            return;
        }
        const char *session = nullptr;
        if ((!g_variant_lookup(created->results, "session_handle", "&o",
                               &session) &&
             !g_variant_lookup(created->results, "session_handle", "&s",
                               &session)) ||
            !session || !g_variant_is_object_path(session))
        {
            started.set_value(std::unexpected(
                "Wayland portal did not return a shortcut session"));
            finish(connection);
            return;
        }
        m_session = session;

        auto bound = bindEntries(connection, entries);
        if (!bound) {
            started.set_value(std::unexpected(bound.error()));
            finish(connection);
            return;
        }

        for (auto &entry : entries) {
            m_callbacks[entry.id] = std::move(entry.callback);
        }
        const auto subscription = g_dbus_connection_signal_subscribe(
            connection, kPortalName, kShortcutsInterface, "Activated",
            kPortalPath, nullptr, G_DBUS_SIGNAL_FLAGS_NONE, activated, this,
            nullptr);
        started.set_value({});
        while (m_running) {
            processCommands(connection);
            g_main_context_iteration(m_context, FALSE);
            std::unique_lock lock(m_commandMutex);
            m_commandCondition.wait_for(
                lock, std::chrono::milliseconds(10),
                [this] { return !m_running || !m_commands.empty(); });
        }
        g_dbus_connection_signal_unsubscribe(connection, subscription);
        finish(connection);
    }

    void finish(GDBusConnection *connection)
    {
        m_callbacks.clear();
        if (connection && !m_session.empty()) {
            GVariant *closed = g_dbus_connection_call_sync(
                connection, kPortalName, m_session.c_str(),
                "org.freedesktop.portal.Session", "Close", nullptr, nullptr,
                G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
            if (closed) {
                g_variant_unref(closed);
            }
        }
        m_session.clear();
        if (connection) {
            g_object_unref(connection);
        }
        g_main_context_pop_thread_default(m_context);
        g_main_context_unref(m_context);
        m_context = nullptr;
        m_running = false;
    }

    std::atomic_bool m_running = false;
    std::thread m_thread;
    GMainContext *m_context = nullptr;
    std::string m_session;
    std::map<std::string, std::function<void()>> m_callbacks;
    std::mutex m_mutex;
    std::map<const void *, PortalEntry> m_entries;
    bool m_dirty = false;
    std::atomic_uint m_sequence{0};
    std::mutex m_commandMutex;
    std::condition_variable m_commandCondition;
    std::deque<std::unique_ptr<Command>> m_commands;
    std::mutex m_storeMutex;
    std::unique_ptr<GnomeShortcutStore> m_store;
};

PortalHotkeyManager &portalHotkeyManager()
{
    static PortalHotkeyManager manager;
    return manager;
}

class PortalHotkey final : public DesktopHotkey
{
public:
    ~PortalHotkey() override
    {
        stop();
    }

    std::expected<void, std::string>
    start(const std::string &shortcut, std::function<void()> callback,
          std::string id, std::string description) override
    {
        stop();
        const auto trigger = portalTrigger(shortcut);
        if (trigger.empty() || !callback) {
            return std::unexpected("unsupported Wayland global shortcut: " +
                                   shortcut);
        }
        auto registered = portalHotkeyManager().registerHotkey(
            this, trigger, std::move(id), std::move(description),
            std::move(callback));
        m_registered = registered.has_value();
        return registered;
    }

    std::expected<void, std::string> commit() override
    {
        return portalHotkeyManager().commit();
    }

    bool syncsDesktopBindings() const override
    {
        return portalHotkeyManager().syncsDesktopBindings();
    }

    bool setDesktopBinding(std::string_view id,
                           const std::string &shortcut) override
    {
        return portalHotkeyManager().setDesktopBinding(std::string(id),
                                                       shortcut);
    }

    void stop() override
    {
        if (!m_registered) {
            return;
        }
        portalHotkeyManager().unregisterHotkey(this);
        m_registered = false;
    }

private:
    bool m_registered = false;
};
} // namespace

std::unique_ptr<DesktopHotkey> createPortalHotkey()
{
    return std::make_unique<PortalHotkey>();
}

std::string portalShortcutId(const std::string &shortcut)
{
    const auto trigger = portalTrigger(shortcut);
    return trigger.empty() ? std::string{} : shortcutId(trigger);
}
} // namespace zenny::core
