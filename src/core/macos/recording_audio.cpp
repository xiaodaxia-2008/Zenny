#include "../recording_audio.h"

namespace zenny::core
{
namespace
{
class NullRecordingAudioCapture final : public RecordingAudioCapture
{
public:
    std::expected<void, std::string> start(RecordingAudioSource,
                                           Samples) override
    {
        return {};
    }

    void stop() override
    {
    }
};
} // namespace

std::unique_ptr<RecordingAudioCapture> createRecordingAudioCapture()
{
    return std::make_unique<NullRecordingAudioCapture>();
}
} // namespace zenny::core
