#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace zenny::core
{

struct ImageView
{
    std::span<const std::uint8_t> pixels;
    int width = 0;
    int height = 0;
    int stride = 0;
    int channels = 0;
};

struct TextRegion
{
    std::string text;
    float x = 0;
    float y = 0;
    float width = 0;
    float height = 0;
};

struct OcrOutput
{
    std::string text;
    std::vector<TextRegion> regions;
};

class OcrService
{
public:
    virtual ~OcrService() = default;
    virtual std::error_code recognize(const ImageView &image, OcrOutput &output) = 0;
};

struct SpeechOutput
{
    std::string text;
    bool isFinal = false;
};

class SpeechRecognition
{
public:
    using Result = std::function<void(const SpeechOutput &)>;
    virtual ~SpeechRecognition() = default;
    virtual std::error_code start(Result result) = 0;
    virtual std::error_code acceptPcm16(std::span<const std::int16_t> samples,
                                        int sampleRate, int channels) = 0;
    virtual void finish() = 0;
    virtual void stop() = 0;
};

struct SynthesizedAudio
{
    std::vector<std::int16_t> pcm;
    int sampleRate = 24000;
    int channels = 1;
};

class TextToSpeech
{
public:
    virtual ~TextToSpeech() = default;
    virtual std::error_code synthesize(const std::string &text,
                                       const std::string &voice, double speed,
                                       SynthesizedAudio &audio) = 0;
};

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
