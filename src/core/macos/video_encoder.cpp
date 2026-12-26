#include "../video_encoder.h"

#include "../app_data_dir.h"

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>

namespace zenny::core
{
std::unique_ptr<VideoEncoder> createMp4Encoder()
{
    return {};
}

std::expected<std::filesystem::path, std::string>
defaultRecordingPath(RecordingFormat format)
{
    const char *home = std::getenv("HOME");
    std::filesystem::path directory =
        (home && *home)
            ? std::filesystem::path(home) / "Movies" / "ZenVoxRecordings"
            : appDataDir() / "recordings";
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
        return std::unexpected("cannot create recording directory: " +
                               ec.message());
    }
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char name[64]{};
    std::strftime(name, sizeof(name), "zenvox_recording_%Y%m%d_%H%M%S", &local);
    const char *extension = format == RecordingFormat::Gif ? ".gif" : ".mp4";
    std::filesystem::path path = directory / (std::string(name) + extension);
    int suffix = 1;
    while (std::filesystem::exists(path, ec)) {
        path = directory /
               (std::string(name) + "_" + std::to_string(suffix++) + extension);
    }
    return path;
}
} // namespace zenny::core
