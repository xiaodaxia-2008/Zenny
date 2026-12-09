#include "../src/core/speaker_embedding.h"

#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <vector>

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 1;
    }
    const auto model = std::filesystem::u8path(argv[1]) /
                       "models/sherpa-onnx-campplus-zh-cn-16k-common/"
                       "3dspeaker_speech_campplus_sv_zh-cn_16k-common.onnx";
    if (!std::filesystem::is_regular_file(model)) {
        return 77;
    }
    auto embedding = zenny::core::SpeakerEmbedding::create(model);
    if (!embedding || (*embedding)->dimension() <= 0) {
        throw std::runtime_error("speaker model initialization failed");
    }
    std::vector<float> audio(16000 * 2);
    for (size_t i = 0; i < audio.size(); ++i) {
        audio[i] = 0.1F * std::sin(static_cast<float>(i) * 0.1F);
    }
    const auto vector = (*embedding)->extract(audio, 16000);
    if (vector.size() != static_cast<size_t>((*embedding)->dimension())) {
        throw std::runtime_error("speaker embedding extraction failed");
    }
    if (zenny::core::SpeakerEmbedding::similarity(vector, vector) < 0.99F) {
        throw std::runtime_error("speaker embedding similarity failed");
    }
    if (!(*embedding)->add("speaker", vector) ||
        (*embedding)->find(vector, 0.5F) !=
            std::optional<std::string>("speaker"))
    {
        throw std::runtime_error("speaker enrollment failed");
    }
    const auto segments = (*embedding)->diarize(audio, 16000);
    if (segments.size() != 1 || segments.front().speakerId != 1 ||
        segments.front().startMs != 0 || segments.front().endMs != 2000)
    {
        throw std::runtime_error("speaker diarization fallback failed");
    }
}
