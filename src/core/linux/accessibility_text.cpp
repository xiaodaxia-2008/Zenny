#include "../screen_capture.h"
#include "desktop_text_input_backends.h"
#include "selection_revision_backends.h"

#include <atspi/atspi.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_set>
#include <utility>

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
using EditableText =
    std::unique_ptr<AtspiEditableText, Unref<AtspiEditableText>>;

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

std::mutex &atspiMutex()
{
    static std::mutex mutex;
    return mutex;
}

bool initializeAtspi()
{
    static const bool initialized = atspi_init() == 0;
    if (initialized) {
        atspi_set_timeout(300, 300);
    }
    return initialized;
}

std::string errorMessage(const char *fallback, GError *error)
{
    std::string message = fallback;
    if (error && error->message && *error->message) {
        message += ": ";
        message += error->message;
    }
    g_clear_error(&error);
    return message;
}

Accessible focusedEditable()
{
    Accessible desktop(atspi_get_desktop(0));
    if (!desktop) {
        return {};
    }
    std::deque<Accessible> queue;
    queue.push_back(std::move(desktop));
    int visited = 0;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!queue.empty() && visited++ < 1200 &&
           std::chrono::steady_clock::now() < deadline)
    {
        auto node = std::move(queue.front());
        queue.pop_front();
        GError *error = nullptr;
        const auto role = atspi_accessible_get_role(node.get(), &error);
        g_clear_error(&error);
        if (hasState(node.get(), ATSPI_STATE_FOCUSED) &&
            hasState(node.get(), ATSPI_STATE_EDITABLE) &&
            role != ATSPI_ROLE_PASSWORD_TEXT)
        {
            return node;
        }
        // Applications expose large hidden menu and tool-view subtrees. They
        // can exhaust the traversal budget before the visible editor is
        // reached (Kate is a common example). Application nodes themselves
        // are not showing, so retain them while pruning other hidden subtrees.
        if (visited > 1 && role != ATSPI_ROLE_APPLICATION &&
            !hasState(node.get(), ATSPI_STATE_SHOWING))
        {
            continue;
        }
        const int count = std::min(childCount(node.get()), 300);
        for (int i = 0; i < count; ++i) {
            if (auto next = child(node.get(), i)) {
                queue.push_back(std::move(next));
            }
        }
    }
    return {};
}

struct EditTarget
{
    Accessible accessible;
    Text text;
    EditableText editable;
};

std::expected<EditTarget, std::string> editTarget()
{
    auto accessible = focusedEditable();
    if (!accessible) {
        return std::unexpected(
            "No focused editable control is exposed through AT-SPI");
    }
    Text text(atspi_accessible_get_text_iface(accessible.get()));
    EditableText editable(
        atspi_accessible_get_editable_text_iface(accessible.get()));
    if (!text || !editable) {
        return std::unexpected(
            "The focused control does not expose editable text through AT-SPI");
    }
    return EditTarget{std::move(accessible), std::move(text),
                      std::move(editable)};
}

std::expected<std::pair<int, int>, std::string> insertionRange(AtspiText *text)
{
    GError *error = nullptr;
    const int selections = atspi_text_get_n_selections(text, &error);
    if (error) {
        return std::unexpected(
            errorMessage("Cannot inspect the focused selection", error));
    }
    if (selections > 0) {
        AtspiRange *selection = atspi_text_get_selection(text, 0, &error);
        if (error || !selection) {
            return std::unexpected(
                errorMessage("Cannot read the focused selection", error));
        }
        const std::pair range{
            std::min(selection->start_offset, selection->end_offset),
            std::max(selection->start_offset, selection->end_offset)};
        g_boxed_free(ATSPI_TYPE_RANGE, selection);
        return range;
    }
    const int caret = atspi_text_get_caret_offset(text, &error);
    if (error || caret < 0) {
        return std::unexpected(
            errorMessage("Cannot read the focused text caret", error));
    }
    return std::pair{caret, caret};
}

std::expected<void, std::string> replaceRange(EditTarget &target, int start,
                                              int end, std::string_view value,
                                              bool copyToClipboard)
{
    GError *error = nullptr;
    if (end > start && !atspi_editable_text_delete_text(target.editable.get(),
                                                        start, end, &error))
    {
        return std::unexpected(
            errorMessage("Cannot replace the focused text", error));
    }
    std::string text(value);
    if (!g_utf8_validate(text.c_str(), static_cast<gssize>(text.size()),
                         nullptr))
    {
        return std::unexpected("Cannot insert invalid UTF-8 text");
    }
    const auto characters = static_cast<int>(g_utf8_strlen(text.c_str(), -1));
    if (!text.empty() &&
        !atspi_editable_text_insert_text(target.editable.get(), start,
                                         text.c_str(), characters, &error))
    {
        return std::unexpected(
            errorMessage("Cannot insert text through AT-SPI", error));
    }
    if (!atspi_text_set_caret_offset(target.text.get(), start + characters,
                                     &error))
    {
        return std::unexpected(
            errorMessage("Cannot update the focused text caret", error));
    }
    if (copyToClipboard && characters > 0 &&
        !atspi_editable_text_copy_text(target.editable.get(), start,
                                       start + characters, &error))
    {
        return std::unexpected(
            errorMessage("Text was inserted but could not be copied", error));
    }
    return {};
}
} // namespace

std::expected<std::string, std::string> readContextWindowText()
{
    // libatspi owns process-global D-Bus state; serialize access from workers.
    std::lock_guard lock(atspiMutex());
    if (!initializeAtspi()) {
        return std::unexpected("Cannot connect to AT-SPI accessibility bus");
    }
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
        // The focused control is the one being corrected: skip its text so it
        // is not fed back as context confirming its own wording.
        const bool focused = hasState(item.node.get(), ATSPI_STATE_FOCUSED);
        Text text(atspi_accessible_get_text_iface(item.node.get()));
        if (text && !focused) {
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

std::expected<void, std::string> outputTextWithAtspi(std::string_view text,
                                                     TextOutputOptions options)
{
    std::lock_guard lock(atspiMutex());
    if (!initializeAtspi()) {
        return std::unexpected("Cannot connect to AT-SPI accessibility bus");
    }
    auto target = editTarget();
    if (!target) {
        return std::unexpected(target.error());
    }
    auto range = insertionRange(target->text.get());
    if (!range) {
        return std::unexpected(range.error());
    }
    return replaceRange(*target, range->first, range->second, text,
                        options.copyToClipboard);
}

std::expected<void, std::string>
replaceStreamedTextWithAtspi(std::string_view previous, std::string_view next,
                             TextOutputOptions options)
{
    std::lock_guard lock(atspiMutex());
    if (!initializeAtspi()) {
        return std::unexpected("Cannot connect to AT-SPI accessibility bus");
    }
    auto target = editTarget();
    if (!target) {
        return std::unexpected(target.error());
    }
    auto range = insertionRange(target->text.get());
    if (!range) {
        return std::unexpected(range.error());
    }
    int start = range->first;
    int end = range->second;
    if (start == end && !previous.empty()) {
        const int characters =
            static_cast<int>(g_utf8_strlen(previous.data(), previous.size()));
        if (characters > start) {
            return std::unexpected(
                "Streamed text is no longer immediately before the caret");
        }
        GError *error = nullptr;
        String current(atspi_text_get_text(target->text.get(),
                                           start - characters, start, &error));
        if (error || !current) {
            return std::unexpected(
                errorMessage("Cannot verify streamed text", error));
        }
        if (std::string_view(current.get()) != previous) {
            return std::unexpected(
                "Focused text changed while recognition was running");
        }
        start -= characters;
    }
    return replaceRange(*target, start, end, next, options.copyToClipboard);
}

std::expected<void, std::string> sendEnterWithAtspi()
{
    std::lock_guard lock(atspiMutex());
    if (!initializeAtspi()) {
        return std::unexpected("Cannot connect to AT-SPI accessibility bus");
    }
    GError *error = nullptr;
    if (!atspi_generate_keyboard_event(0xff0d, nullptr, ATSPI_KEY_SYM, &error))
    {
        return std::unexpected(
            errorMessage("Cannot send Enter through AT-SPI", error));
    }
    return {};
}

std::expected<void, std::string> reviseSelectionWithAtspi(
    const std::function<
        std::expected<std::string, std::string>(std::string_view)> &revise,
    TextOutputOptions options, bool *revisionStarted)
{
    if (revisionStarted) {
        *revisionStarted = false;
    }
    if (!revise) {
        return std::unexpected("No revision handler");
    }
    std::unique_lock lock(atspiMutex());
    if (!initializeAtspi()) {
        return std::unexpected("Cannot connect to AT-SPI accessibility bus");
    }
    auto target = editTarget();
    if (!target) {
        return std::unexpected(target.error());
    }
    auto range = insertionRange(target->text.get());
    if (!range) {
        return std::unexpected(range.error());
    }
    if (range->first == range->second) {
        return std::unexpected("No selected text in the focused control");
    }
    GError *error = nullptr;
    String selected(atspi_text_get_text(target->text.get(), range->first,
                                        range->second, &error));
    if (error || !selected || !*selected) {
        return std::unexpected(
            errorMessage("Cannot read the selected text", error));
    }
    const std::string original = selected.get();
    lock.unlock();

    if (revisionStarted) {
        *revisionStarted = true;
    }
    auto revised = revise(original);
    if (!revised) {
        return std::unexpected(revised.error());
    }
    const auto first = revised->find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const std::string replacement = revised->substr(
        first, revised->find_last_not_of(" \t\r\n") - first + 1);
    if (replacement == original) {
        return {};
    }

    lock.lock();
    if (!hasState(target->accessible.get(), ATSPI_STATE_FOCUSED) ||
        !hasState(target->accessible.get(), ATSPI_STATE_EDITABLE))
    {
        return std::unexpected("Focused control changed during revision");
    }
    auto currentRange = insertionRange(target->text.get());
    if (!currentRange || *currentRange != *range) {
        return std::unexpected("Selection changed during revision");
    }
    error = nullptr;
    String current(atspi_text_get_text(target->text.get(), range->first,
                                       range->second, &error));
    if (error || !current || std::string_view(current.get()) != original) {
        return std::unexpected(
            errorMessage("Selected text changed during revision", error));
    }
    return replaceRange(*target, range->first, range->second, replacement,
                        options.copyToClipboard);
}
} // namespace zenny::core
