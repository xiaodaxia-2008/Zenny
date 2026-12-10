#pragma once

#include <functional>
#include <memory>
#include <string>

namespace zenny::core
{
struct TrayCallbacks
{
    std::function<void()> onExit;
};

class SystemTray
{
public:
    virtual ~SystemTray() = default;
    virtual bool start(const std::string &tooltip, const std::string &webUiUrl,
                       TrayCallbacks callbacks) = 0;
    virtual void stop() = 0;
};

// Returns nullptr on platforms without a native system tray implementation.
std::unique_ptr<SystemTray> createSystemTray();
} // namespace zenny::core
