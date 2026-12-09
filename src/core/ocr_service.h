#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace zenny::core
{
struct PpOcrRegion
{
    std::string text;
    float x = 0;
    float y = 0;
    float width = 0;
    float height = 0;
};

struct PpOcrResult
{
    std::string text;
    std::vector<PpOcrRegion> regions;
    int width = 0;
    int height = 0;
};

class PpOcrService final
{
public:
    explicit PpOcrService(const std::filesystem::path &modelDir);
    ~PpOcrService();
    PpOcrResult recognize(std::span<const std::uint8_t> encoded);
    PpOcrResult recognizeRgba(std::span<const std::uint8_t> pixels, int width,
                              int height, std::size_t stride);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

class OcrModelCache final
{
public:
    void load(const std::filesystem::path &modelDir);
    PpOcrResult recognize(const std::filesystem::path &modelDir,
                          std::span<const std::uint8_t> encoded);
    PpOcrResult recognizeRgba(const std::filesystem::path &modelDir,
                              std::span<const std::uint8_t> pixels, int width,
                              int height, std::size_t stride);

private:
    PpOcrService &get(const std::filesystem::path &modelDir);
    std::mutex m_mutex;
    std::filesystem::path m_modelDir;
    std::unique_ptr<PpOcrService> m_service;
};
} // namespace zenny::core
