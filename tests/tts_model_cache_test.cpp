#include "core/tts_service.h"

#include <exception>
#include <filesystem>

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 1;
    }
    const auto model = std::filesystem::path(argv[1]) / "vits-melo-tts-zh_en";
    if (!std::filesystem::exists(model / "model.onnx")) {
        return 77;
    }
    zenny::core::TtsModelCache cache;
    if (cache.synthesizeAudio(model, "你好", 1.0F).samples.empty()) {
        return 2;
    }
    try {
        cache.synthesizeAudio(model / "missing", "你好", 1.0F);
        return 3;
    }
    catch (const std::exception &) {
    }
    return cache.synthesizeAudio(model, "你好", 1.0F).samples.empty() ? 4 : 0;
}
