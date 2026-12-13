#pragma once

#include "../desktop_text_input.h"

#include <optional>

namespace zenny::core
{
std::expected<void, std::string> outputTextWithAtspi(std::string_view text,
                                                     TextOutputOptions options);
std::expected<void, std::string>
replaceStreamedTextWithAtspi(std::string_view previous, std::string_view next,
                             TextOutputOptions options);
std::expected<void, std::string> sendEnterWithAtspi();

std::expected<void, std::string>
outputTextWithWayland(std::string_view text, TextOutputOptions options);
std::expected<void, std::string> copyTextWithWayland(std::string_view text);
std::optional<std::string> snapshotWaylandClipboardText();
std::expected<std::string, std::string> readWaylandClipboardText();
std::expected<void, std::string> sendCopyShortcutWithWayland();
std::expected<void, std::string> sendPasteShortcutWithWayland();
std::expected<void, std::string> clearWaylandClipboard();
std::expected<void, std::string>
replaceStreamedTextWithWayland(std::string_view previous, std::string_view next,
                               TextOutputOptions options);
std::expected<void, std::string> sendEnterWithWayland();

std::expected<void, std::string> outputTextWithX11(std::string_view text,
                                                   TextOutputOptions options);
std::expected<void, std::string> copyTextWithX11(std::string_view text);
std::expected<void, std::string>
replaceStreamedTextWithX11(std::string_view previous, std::string_view next,
                           TextOutputOptions options);
std::expected<void, std::string> sendEnterWithX11();
} // namespace zenny::core
