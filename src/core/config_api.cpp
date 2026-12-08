#include "config_api.h"
#include <cmath>
#include <set>
#include <utility>

namespace zenny::core
{
ValidationResult validateConfigPatch(const nlohmann::json &patch)
{
    const auto fail = [](std::string error) {
        return ValidationResult{false, std::move(error)};
    };
    if (!patch.is_object() || patch.empty()) {
        return fail("update_config requires a non-empty object");
    }
    for (const auto &[key, value] : patch.items()) {
        if (key == "language" || key == "theme" || key == "activeMode") {
            if (!value.is_string()) {
                return fail(key + " must be a string");
            }
            const std::set<std::string> allowed =
                key == "language" ? std::set<std::string>{"system", "zh", "en"}
                : key == "theme"
                    ? std::set<std::string>{"system", "light", "dark"}
                    : std::set<std::string>{"asr_only", "asr_llm",
                                            "asr_llm_ocr"};
            if (!allowed.contains(value.get<std::string>())) {
                return fail(key + " is not supported");
            }
        }
        else if (key == "triggerHotkey" || key == "modeSwitchHotkey" ||
                 key == "revisionHotkey")
        {
            if (!value.is_string()) {
                return fail(key + " must be a string");
            }
        }
        else if (key == "useClipboard" || key == "copyToClipboard" ||
                 key == "restoreClipboard" || key == "startMinimized")
        {
            if (!value.is_boolean()) {
                return fail(key + " must be boolean");
            }
        }
        else if (key == "pasteDelayMs") {
            if (!value.is_number_integer() || value < 0 || value > 5000) {
                return fail(
                    "pasteDelayMs must be an integer between 0 and 5000");
            }
        }
        else if (key == "overlayOpacity") {
            if (!value.is_number()) {
                return fail("overlayOpacity must be a number");
            }
            const double opacity = value.get<double>();
            if (!std::isfinite(opacity) || opacity < 0.1 || opacity > 1.0) {
                return fail("overlayOpacity must be between 0.1 and 1.0");
            }
        }
        else {
            return fail("configuration field is not exposed: " + key);
        }
    }
    return {true, {}};
}
} // namespace zenny::core
