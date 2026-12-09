#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace zenny::core
{
struct TtsAudio
{
    std::vector<float> samples;
    int sampleRate = 0;
};

class TtsService final
{
public:
    explicit TtsService(const std::filesystem::path &modelDir);
    ~TtsService();
    TtsAudio synthesizeAudio(const std::string &text, float speed);
    std::vector<std::uint8_t> synthesize(const std::string &text, float speed);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

class TtsModelCache final
{
public:
    TtsAudio synthesizeAudio(const std::filesystem::path &modelDir,
                             const std::string &text, float speed);
    std::vector<std::uint8_t> synthesize(const std::filesystem::path &modelDir,
                                         const std::string &text, float speed);

private:
    TtsService &get(const std::filesystem::path &modelDir);
    std::mutex m_mutex;
    std::filesystem::path m_modelDir;
    std::unique_ptr<TtsService> m_service;
};
} // namespace zenny::core
