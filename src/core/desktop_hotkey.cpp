#include "desktop_hotkey.h"
#include <array>
#include <cctype>

namespace zenny::core
{
std::string canonicalSingleKeyName(std::string_view name)
{
    std::string key;
    for (const unsigned char c : name) {
        if (c == ' ' || c == '_' || c == '-') {
            continue;
        }
        key.push_back(static_cast<char>(std::tolower(c)));
    }
    static constexpr std::array aliases{std::pair{"leftctrl", "LeftCtrl"},
                                        std::pair{"leftcontrol", "LeftCtrl"},
                                        std::pair{"lctrl", "LeftCtrl"},
                                        std::pair{"lcontrol", "LeftCtrl"},
                                        std::pair{"vklcontrol", "LeftCtrl"},
                                        std::pair{"rightctrl", "RightCtrl"},
                                        std::pair{"rightcontrol", "RightCtrl"},
                                        std::pair{"rctrl", "RightCtrl"},
                                        std::pair{"rcontrol", "RightCtrl"},
                                        std::pair{"vkrcontrol", "RightCtrl"},
                                        std::pair{"leftalt", "LeftAlt"},
                                        std::pair{"lalt", "LeftAlt"},
                                        std::pair{"leftmenu", "LeftAlt"},
                                        std::pair{"vklmenu", "LeftAlt"},
                                        std::pair{"rightalt", "RightAlt"},
                                        std::pair{"ralt", "RightAlt"},
                                        std::pair{"rightmenu", "RightAlt"},
                                        std::pair{"vkrmenu", "RightAlt"},
                                        std::pair{"altgr", "RightAlt"},
                                        std::pair{"leftshift", "LeftShift"},
                                        std::pair{"lshift", "LeftShift"},
                                        std::pair{"vklshift", "LeftShift"},
                                        std::pair{"rightshift", "RightShift"},
                                        std::pair{"rshift", "RightShift"},
                                        std::pair{"vkrshift", "RightShift"},
                                        std::pair{"leftwin", "LeftWin"},
                                        std::pair{"leftwindows", "LeftWin"},
                                        std::pair{"lwin", "LeftWin"},
                                        std::pair{"vklwin", "LeftWin"},
                                        std::pair{"leftmeta", "LeftWin"},
                                        std::pair{"leftsuper", "LeftWin"},
                                        std::pair{"rightwin", "RightWin"},
                                        std::pair{"rightwindows", "RightWin"},
                                        std::pair{"rwin", "RightWin"},
                                        std::pair{"vkrwin", "RightWin"},
                                        std::pair{"rightmeta", "RightWin"},
                                        std::pair{"rightsuper", "RightWin"}};
    for (const auto &[alias, canonical] : aliases) {
        if (key == alias) {
            return canonical;
        }
    }
    return {};
}
} // namespace zenny::core
