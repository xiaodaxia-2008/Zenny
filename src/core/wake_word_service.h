#pragma once

#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace zenny::core
{
struct WakeWordPreset
{
    std::string_view label;
    std::string_view keywordRule;
};

struct WakeWordModelSpec
{
    std::string_view language;
    std::string_view dirName;
    std::string_view url;
};

WakeWordModelSpec wakeWordModelSpec(std::string_view language);
const std::vector<WakeWordPreset> &wakeWordPresets();
bool isWakeWordModelInstalled(const std::filesystem::path &modelDir);

class WakeWordService final
{
public:
    WakeWordService();
    ~WakeWordService();

    WakeWordService(const WakeWordService &) = delete;
    WakeWordService &operator=(const WakeWordService &) = delete;

    std::expected<void, std::string>
    start(const std::filesystem::path &modelDir, std::string_view wakeWord,
          std::string_view language,
          std::function<void(std::string_view)> onDetected);
    void stop();
    bool running() const;
    std::filesystem::path activeModelDir() const;
    std::string activeWakeWord() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace zenny::core
