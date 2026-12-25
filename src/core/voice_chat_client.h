#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace zenny::core
{
// Converts Markdown text from an assistant reply into clean text suitable for
// TTS playback (drops fenced code blocks, strips formatting tokens).
std::string stripMarkdownForSpeech(const std::string &markdown);

// Transcribes mono PCM16 audio via Zenny's local OpenAI-compatible ASR
// endpoint (/v1/audio/transcriptions).
std::expected<std::string, std::string>
transcribeUtteranceLocal(std::span<const std::int16_t> pcm16, int sampleRate,
                         const std::string &baseUrl = "http://127.0.0.1:8767");

// Synthesizes speech WAV bytes via Zenny's local OpenAI-compatible TTS
// endpoint (/v1/audio/speech), honoring the active Edge/Melo TTS config.
std::expected<std::vector<std::uint8_t>, std::string>
synthesizeSpeechLocal(const std::string &text,
                      const std::string &baseUrl = "http://127.0.0.1:8767",
                      float speed = 1.0f);
} // namespace zenny::core
