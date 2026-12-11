#include "desktop_hotkey_backends.h"

#include <gio/gio.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <mutex>
#include <sstream>
#include <thread>

namespace zenny::core
{
namespace
{
constexpr char kPortalName[] = "org.freedesktop.portal.Desktop";
constexpr char kPortalPath[] = "/org/freedesktop/portal/desktop";
constexpr char kShortcutsInterface[] = "org.freedesktop.portal.GlobalShortcuts";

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

class PortalHotkey final : public DesktopHotkey
{
public:
    ~PortalHotkey() override
    {
        stop();
    }

    std::expected<void, std::string>
    start(const std::string &shortcut, std::function<void()> callback) override
    {
        stop();
        const auto trigger = portalTrigger(shortcut);
        if (trigger.empty() || !callback) {
            return std::unexpected("unsupported Wayland global shortcut: " +
                                   shortcut);
        }
        std::promise<std::expected<void, std::string>> started;
        auto ready = started.get_future();
        m_running = true;
        const auto id = shortcutId(trigger);
        m_thread =
            std::thread([this, trigger, id, callback = std::move(callback),
                         started = std::move(started)]() mutable {
                run(trigger, id, std::move(callback), std::move(started));
            });
        return ready.get();
    }

    void stop() override
    {
        m_running = false;
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

private:
    static void activated(GDBusConnection *, const gchar *, const gchar *,
                          const gchar *, const gchar *, GVariant *parameters,
                          gpointer userData)
    {
        auto &self = *static_cast<PortalHotkey *>(userData);
        const char *session = nullptr;
        const char *id = nullptr;
        std::uint64_t timestamp = 0;
        GVariant *options = nullptr;
        g_variant_get(parameters, "(&o&st@a{sv})", &session, &id, &timestamp,
                      &options);
        if (options) {
            g_variant_unref(options);
        }
        if (self.m_running && self.m_session == session &&
            self.m_shortcutId == id && self.m_callback)
        {
            self.m_callback();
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
            return std::unexpected("Wayland global shortcut request timed out");
        }
        if (state.response != 0) {
            return std::unexpected(
                state.response == 1 ? "Wayland global shortcut was denied"
                                    : "Wayland global shortcut setup failed");
        }
        return state;
    }

    void run(const std::string &trigger, const std::string &shortcutId,
             std::function<void()> callback,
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

        static std::atomic_uint sequence{0};
        const auto number = ++sequence;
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
        if (!g_variant_lookup(created->results, "session_handle", "&o",
                              &session) ||
            !session)
        {
            started.set_value(std::unexpected(
                "Wayland portal did not return a shortcut session"));
            finish(connection);
            return;
        }
        m_session = session;
        m_shortcutId = shortcutId;

        GVariantBuilder properties;
        g_variant_builder_init(&properties, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(
            &properties, "{sv}", "description",
            g_variant_new_string("Activate Zenny voice input"));
        g_variant_builder_add(&properties, "{sv}", "preferred_trigger",
                              g_variant_new_string(trigger.c_str()));
        GVariantBuilder shortcuts;
        g_variant_builder_init(&shortcuts, G_VARIANT_TYPE("a(sa{sv})"));
        g_variant_builder_add(&shortcuts, "(s@a{sv})", m_shortcutId.c_str(),
                              g_variant_builder_end(&properties));
        GVariantBuilder bindOptions;
        g_variant_builder_init(&bindOptions, G_VARIANT_TYPE("a{sv}"));
        const std::string bindToken = "zenny_bind_" + std::to_string(number);
        g_variant_builder_add(&bindOptions, "{sv}", "handle_token",
                              g_variant_new_string(bindToken.c_str()));
        auto bound =
            callRequest(connection, "BindShortcuts",
                        g_variant_new("(o@a(sa{sv})s@a{sv})", m_session.c_str(),
                                      g_variant_builder_end(&shortcuts), "",
                                      g_variant_builder_end(&bindOptions)));
        if (!bound) {
            started.set_value(std::unexpected(bound.error()));
            finish(connection);
            return;
        }

        m_callback = std::move(callback);
        const auto subscription = g_dbus_connection_signal_subscribe(
            connection, kPortalName, kShortcutsInterface, "Activated",
            kPortalPath, nullptr, G_DBUS_SIGNAL_FLAGS_NONE, activated, this,
            nullptr);
        started.set_value({});
        while (m_running) {
            g_main_context_iteration(m_context, FALSE);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        g_dbus_connection_signal_unsubscribe(connection, subscription);
        if (!m_session.empty()) {
            GVariant *closed = g_dbus_connection_call_sync(
                connection, kPortalName, m_session.c_str(),
                "org.freedesktop.portal.Session", "Close", nullptr, nullptr,
                G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
            if (closed) {
                g_variant_unref(closed);
            }
        }
        finish(connection);
    }

    void finish(GDBusConnection *connection)
    {
        m_callback = {};
        m_session.clear();
        m_shortcutId.clear();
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
    std::string m_shortcutId;
    std::function<void()> m_callback;
};
} // namespace

std::unique_ptr<DesktopHotkey> createPortalHotkey()
{
    return std::make_unique<PortalHotkey>();
}
} // namespace zenny::core
