#pragma once

#include "asr_service.h"
#include <optional>

namespace zenny::core
{
class AsrIncremental;

class AsrSession final
{
public:
    explicit AsrSession(const AsrConfig &config,
                        std::optional<std::chrono::seconds> maxDuration = std::chrono::minutes(10));
    ~AsrSession();
    std::string accept(std::span<const std::uint8_t> pcm, int rate, int channels);
    std::string finish();
    void reset();
    bool streaming() const;

private:
    AsrService m_service;
    std::unique_ptr<AsrIncremental> m_offline;
    std::optional<std::chrono::seconds> m_maxDuration;
};
} // namespace zenny::core
