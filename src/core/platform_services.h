#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <system_error>

namespace zenny::core
{

// Platform implementations own their native resources. Callbacks must stop
// before stop() or unregisterHotkey() returns.
class AudioCapture
{
public:
    using Samples = std::function<void(std::span<const std::int16_t>)>;
    virtual ~AudioCapture() = default;
    virtual std::error_code start(int sampleRate, int channels,
                                  Samples samples) = 0;
    virtual void stop() = 0;
};

class GlobalHotkeys
{
public:
    using Callback = std::function<void()>;
    virtual ~GlobalHotkeys() = default;
    virtual std::error_code registerHotkey(const std::string &id,
                                           const std::string &shortcut,
                                           Callback callback) = 0;
    virtual void unregisterHotkey(const std::string &id) = 0;
};

class TextIntegration
{
public:
    virtual ~TextIntegration() = default;
    virtual std::error_code insertText(const std::string &utf8) = 0;
    virtual std::error_code copySelection(std::string &utf8) = 0;
};

} // namespace zenny::core
