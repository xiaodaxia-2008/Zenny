#include "core/recording_service.h"

#include <stdexcept>

class FakeCapture final : public zenny::core::AudioCapture
{
public:
    std::error_code start(int rate, int channels, Samples callback) override
    {
        if (rate != 16000 || channels != 1) {
            return std::make_error_code(std::errc::invalid_argument);
        }
        samples = std::move(callback);
        return {};
    }

    void stop() override
    {
        samples = {};
    }

    Samples samples;
};

int main()
{
    auto device = std::make_unique<FakeCapture>();
    auto *fake = device.get();
    zenny::core::RecordingService recording(std::move(device));
    if (auto started = recording.start(); !started) {
        throw std::runtime_error(started.error());
    }
    const std::vector<std::int16_t> chunk(16000 * 60 * 10 + 1, 42);
    fake->samples(chunk);
    const auto overflow = recording.stop();
    if (overflow || overflow.error() != "recording exceeds 10 minutes") {
        throw std::runtime_error("oversized recording was silently truncated");
    }
    if (auto started = recording.start(); !started) {
        throw std::runtime_error(started.error());
    }
    fake->samples(std::span(chunk).first(4));
    const auto output = recording.stop();
    if (!output || output->size() != 4) {
        throw std::runtime_error("recording did not recover after limit");
    }
    std::size_t delivered = 0;
    zenny::core::RecordingOptions options;
    options.maxSamples = std::nullopt;
    options.retainSamples = false;
    options.onSamples = [&](std::span<const std::int16_t> data) {
        delivered += data.size();
    };
    if (!recording.start(std::move(options))) {
        throw std::runtime_error("streaming recording failed to start");
    }
    fake->samples(std::span(chunk).first(6));
    const auto streamed = recording.stop();
    if (!streamed || !streamed->empty() || delivered != 6) {
        throw std::runtime_error("streaming recording did not deliver samples");
    }
}
