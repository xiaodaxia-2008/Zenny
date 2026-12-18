#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

namespace zenny::core
{
struct InputSnapshot
{
    int cursorX = 0;
    int cursorY = 0;
    bool cursorValid = false;
    bool leftButtonDown = false;
    std::vector<std::string> keyLabels;
};

// Tracks global mouse position/clicks and keyboard presses for recording
// overlays. Platform implementations must not swallow user input.
class InputTracker
{
public:
    virtual ~InputTracker() = default;
    virtual std::expected<void, std::string> start() = 0;
    virtual void stop() = 0;
    virtual InputSnapshot poll() = 0;
    virtual void clear() = 0;
};

std::unique_ptr<InputTracker> createInputTracker();
} // namespace zenny::core
