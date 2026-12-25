#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>

namespace zenny::gui
{
// Lightweight miniaudio player for WAV bytes returned by TTS synthesis.
class VoicePcmPlayer final
{
public:
    VoicePcmPlayer();
    ~VoicePcmPlayer();

    VoicePcmPlayer(const VoicePcmPlayer &) = delete;
    VoicePcmPlayer &operator=(const VoicePcmPlayer &) = delete;

    std::expected<void, std::string>
    playWav(std::span<const std::uint8_t> wavBytes);
    void stop();
    bool isPlaying() const;
    bool isFinished() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace zenny::gui
