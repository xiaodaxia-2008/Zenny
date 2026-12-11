#pragma once

#include "../selection_revision.h"

namespace zenny::core
{
std::expected<void, std::string> reviseSelectionWithAtspi(
    const std::function<
        std::expected<std::string, std::string>(std::string_view)> &revise,
    TextOutputOptions options, bool *revisionStarted = nullptr);
} // namespace zenny::core
