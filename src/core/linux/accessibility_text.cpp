#include "../screen_capture.h"

#include <atspi/atspi.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_set>

namespace zenny::core
{
namespace
{
template <class T>
struct Unref
{
    void operator()(T *object) const
    {
        if (object) {
            g_object_unref(object);
        }
    }
};

using Accessible = std::unique_ptr<AtspiAccessible, Unref<AtspiAccessible>>;
using State = std::unique_ptr<AtspiStateSet, Unref<AtspiStateSet>>;
using Text = std::unique_ptr<AtspiText, Unref<AtspiText>>;

struct GlibFree
{
    void operator()(char *value) const
    {
        g_free(value);
    }
};

using String = std::unique_ptr<char, GlibFree>;

Accessible child(AtspiAccessible *node, int index)
{
    GError *error = nullptr;
    Accessible result(atspi_accessible_get_child_at_index(node, index, &error));
    g_clear_error(&error);
    return result;
}

int childCount(AtspiAccessible *node)
{
    GError *error = nullptr;
    const int count = atspi_accessible_get_child_count(node, &error);
    g_clear_error(&error);
    return std::max(0, count);
}

bool hasState(AtspiAccessible *node, AtspiStateType wanted)
{
    State state(atspi_accessible_get_state_set(node));
    return state && atspi_state_set_contains(state.get(), wanted);
}
} // namespace

std::expected<std::string, std::string> readContextWindowText()
{
    // libatspi owns process-global D-Bus state; serialize access from workers.
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    static const bool initialized = atspi_init() == 0;
    if (!initialized) {
        return std::unexpected("Cannot connect to AT-SPI accessibility bus");
    }
    atspi_set_timeout(300, 300);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    Accessible desktop(atspi_get_desktop(0));
    if (!desktop) {
        return std::unexpected("AT-SPI desktop is unavailable");
    }
    Accessible active;
    const int apps = std::min(childCount(desktop.get()), 150);
    for (int i = 0;
         i < apps && !active && std::chrono::steady_clock::now() < deadline;
         ++i)
    {
        auto app = child(desktop.get(), i);
        if (!app) {
            continue;
        }
        const int windows = std::min(childCount(app.get()), 100);
        for (int j = 0;
             j < windows && std::chrono::steady_clock::now() < deadline; ++j)
        {
            auto window = child(app.get(), j);
            if (window && hasState(window.get(), ATSPI_STATE_ACTIVE) &&
                hasState(window.get(), ATSPI_STATE_SHOWING))
            {
                active = std::move(window);
                break;
            }
        }
    }
    if (!active) {
        return std::unexpected("No active window available through AT-SPI");
    }

    struct Item
    {
        Accessible node;
        int depth;
    };

    std::deque<Item> queue;
    queue.push_back({std::move(active), 0});
    std::string collected;
    std::unordered_set<std::string> seen;
    int visited = 0;
    constexpr std::size_t maxBytes = 12000;
    const auto append = [&](const char *value) {
        if (!value || !*value || !g_utf8_validate(value, -1, nullptr)) {
            return;
        }
        std::string text(value);
        const auto first = text.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) {
            return;
        }
        text = text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
        if (!seen.insert(text).second) {
            return;
        }
        const auto available = maxBytes - collected.size();
        if (available <= 1) {
            return;
        }
        if (!collected.empty()) {
            collected += '\n';
        }
        const auto remaining = maxBytes - collected.size();
        if (text.size() > remaining) {
            text.resize(remaining);
            while (!text.empty() &&
                   !g_utf8_validate(text.data(), text.size(), nullptr))
            {
                text.pop_back();
            }
        }
        collected += text;
    };
    while (!queue.empty() && visited < 350 && collected.size() < maxBytes &&
           std::chrono::steady_clock::now() < deadline)
    {
        auto item = std::move(queue.front());
        queue.pop_front();
        ++visited;
        GError *error = nullptr;
        const auto role = atspi_accessible_get_role(item.node.get(), &error);
        g_clear_error(&error);
        if (role == ATSPI_ROLE_PASSWORD_TEXT ||
            !hasState(item.node.get(), ATSPI_STATE_SHOWING))
        {
            continue;
        }
        String name(atspi_accessible_get_name(item.node.get(), &error));
        g_clear_error(&error);
        append(name.get());
        Text text(atspi_accessible_get_text_iface(item.node.get()));
        if (text) {
            const int length =
                atspi_text_get_character_count(text.get(), &error);
            g_clear_error(&error);
            if (length > 0) {
                String content(atspi_text_get_text(
                    text.get(), 0, std::min(length, 4000), &error));
                g_clear_error(&error);
                append(content.get());
            }
        }
        if (item.depth >= 12) {
            continue;
        }
        const int count =
            std::min(childCount(item.node.get()),
                     350 - visited - static_cast<int>(queue.size()));
        for (int i = 0;
             i < count && std::chrono::steady_clock::now() < deadline; ++i)
        {
            if (auto next = child(item.node.get(), i)) {
                queue.push_back({std::move(next), item.depth + 1});
            }
        }
    }
    if (collected.size() < 4) {
        return std::unexpected("AT-SPI returned insufficient text");
    }
    return collected;
}
} // namespace zenny::core
