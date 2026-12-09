#include "../src/cli/asr_config.h"
#include "../src/core/asr_incremental.h"
#include "../src/core/asr_service.h"

#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <vector>

int main(int argc, char **argv)
{
    if (argc != 3 && argc != 4) {
        return 1;
    }
    const std::filesystem::path root = std::filesystem::u8path(argv[1]);
    const std::filesystem::path pcmPath = std::filesystem::u8path(argv[2]);
    std::ifstream configFile(root / "resources/misc/config.json");
    nlohmann::json config = nlohmann::json::parse(configFile);
    auto offlineConfig =
        zenny::headless::asrConfigFromJson(config, root / "models");
    if (argc == 4) {
        const auto vadPath = std::filesystem::u8path(argv[3]) /
                             "sherpa-onnx-silero-vad" / "silero_vad.onnx";
        if (std::filesystem::is_regular_file(vadPath)) {
            offlineConfig.vadModelPath = vadPath;
        }
    }
    zenny::core::AsrService service(offlineConfig);
    zenny::core::AsrIncremental session(service);
    std::ifstream file(pcmPath, std::ios::binary);
    std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(file), {}};
    if (bytes.empty() || bytes.size() % 2) {
        throw std::runtime_error("invalid PCM fixture");
    }
    std::vector<std::int16_t> stereo;
    for (size_t i = 0; i < bytes.size(); i += 2) {
        const auto value =
            static_cast<std::int16_t>(bytes[i] | bytes[i + 1] << 8);
        stereo.push_back(value);
        stereo.push_back(value);
    }
    std::string partial;
    for (int i = 0; i < 4; ++i) {
        partial = session.accept(stereo, 16000, 2);
    }
    if (partial.empty()) {
        throw std::runtime_error("long recording did not yield partial text");
    }
    const auto final = session.finish();
    if (final.empty() || final.size() < partial.size()) {
        throw std::runtime_error("missing final ASR text");
    }
    session.accept(stereo, 16000, 2);
    session.reset();
    if (!session.finish().empty()) {
        throw std::runtime_error("reset did not clear the session");
    }
    session.accept(stereo, 16000, 2);
    try {
        session.accept(stereo, 48000, 2);
        throw std::runtime_error("changed sample rate was accepted");
    }
    catch (const std::invalid_argument &) {
    }
    session.reset();
    if (argc == 4) {
        config["settings"]["asrProviderId"] =
            "streaming-paraformer-bilingual-zh-en-punct-int8";
        zenny::core::AsrService online(zenny::headless::asrConfigFromJson(
            config, std::filesystem::u8path(argv[3])));
        std::vector<std::int16_t> upsampled;
        upsampled.reserve(stereo.size() * 3);
        for (std::size_t i = 0; i < stereo.size(); i += 2) {
            for (int repeat = 0; repeat < 3; ++repeat) {
                upsampled.push_back(stereo[i]);
                upsampled.push_back(stereo[i + 1]);
            }
        }
        online.startStream();
        const auto intermediate = online.acceptStream(upsampled, 48000, 2);
        if (intermediate.empty() || online.finishStream().empty()) {
            throw std::runtime_error("48 kHz stereo stream produced no text");
        }
        online.startStream();
        online.acceptStream(upsampled, 48000, 2);
        try {
            online.acceptStream(stereo, 16000, 2);
            throw std::runtime_error("stream accepted a sample rate change");
        }
        catch (const std::invalid_argument &) {
        }
        online.cancelStream();
    }
}
