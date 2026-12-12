#pragma once
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace zenny::core
{
std::string canonicalSingleKeyName(std::string_view name);

class DesktopHotkey
{
public:
    virtual ~DesktopHotkey() = default;
    virtual std::expected<void, std::string>
    start(const std::string &shortcut, std::function<void()> callback,
          std::string id = {}, std::string description = {}) = 0;
    virtual std::expected<void, std::string> commit()
    {
        return {};
    }
    virtual void stop() = 0;
};

std::unique_ptr<DesktopHotkey> createDesktopHotkey();
} // namespace zenny::core
