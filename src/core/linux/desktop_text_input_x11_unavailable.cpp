#include "desktop_text_input_backends.h"

namespace zenny::core
{
std::expected<void, std::string> outputTextWithX11(std::string_view,
                                                   TextOutputOptions)
{
    return std::unexpected("X11 text input is unavailable");
}

std::expected<void, std::string> replaceStreamedTextWithX11(std::string_view,
                                                            std::string_view,
                                                            TextOutputOptions)
{
    return std::unexpected("X11 text input is unavailable");
}

std::expected<void, std::string> sendEnterWithX11()
{
    return std::unexpected("X11 text input is unavailable");
}
} // namespace zenny::core
