#include "../video_editor.h"

namespace zenny::core
{
namespace
{
class NullVideoEditor final : public VideoEditor
{
public:
    std::expected<VideoInfo, std::string>
    probe(const std::filesystem::path &) override
    {
        return std::unexpected(
            "video editing is not supported on this platform");
    }

    std::expected<VideoFrame, std::string>
    frameAt(const std::filesystem::path &, double) override
    {
        return std::unexpected(
            "video editing is not supported on this platform");
    }

    std::expected<void, std::string>
    exportTrimmed(const std::filesystem::path &, const std::filesystem::path &,
                  const VideoEditOptions &) override
    {
        return std::unexpected(
            "video editing is not supported on this platform");
    }

    std::expected<AudioPcm, std::string>
    extractAudio(const std::filesystem::path &, int, int) override
    {
        return std::unexpected(
            "video editing is not supported on this platform");
    }
};
} // namespace

std::unique_ptr<VideoEditor> createVideoEditor()
{
    return std::make_unique<NullVideoEditor>();
}

std::expected<std::optional<std::filesystem::path>, std::string>
openVideoFileDialog(std::string_view)
{
    return std::unexpected(
        "video file dialog is not supported on this platform");
}
} // namespace zenny::core
