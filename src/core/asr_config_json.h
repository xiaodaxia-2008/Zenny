#pragma once

#include "asr_config.h"
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace zenny::core
{
inline AsrConfig asrConfigFromJson(const nlohmann::json &document,
                                   std::filesystem::path modelsDir)
{
    const auto &settings = document.at("settings");
    const auto &source =
        document.at("asrPresets")
            .at(settings.at("asrProviderId").get<std::string>());
    AsrPreset preset;
    preset.type = source.at("type").get<std::string>();
    preset.hotwordsSupport = source.value("hotwordsSupport", false);
    preset.modelDirName = source.at("modelDirName").get<std::string>();
    preset.files = source.at("files").get<std::map<std::string, std::string>>();
    auto &p = preset.params;
    p.language = "auto";
    const auto &params = source.at("params");
    p.sampleRate = params.value("sampleRate", p.sampleRate);
    p.featureDim = params.value("featureDim", p.featureDim);
    p.numThreads = params.value("numThreads", p.numThreads);
    p.language = params.value("language", p.language);
    p.modelingUnit = params.value("modelingUnit", p.modelingUnit);
    p.senseVoiceUseItn = params.value("senseVoiceUseItn", p.senseVoiceUseItn);
    p.funasrSystemPrompt =
        params.value("funasrSystemPrompt", p.funasrSystemPrompt);
    p.funasrUserPrompt = params.value("funasrUserPrompt", p.funasrUserPrompt);
    p.funasrMaxNewTokens =
        params.value("funasrMaxNewTokens", p.funasrMaxNewTokens);
    p.funasrTemperature =
        params.value("funasrTemperature", p.funasrTemperature);
    p.funasrTopP = params.value("funasrTopP", p.funasrTopP);
    p.funasrSeed = params.value("funasrSeed", p.funasrSeed);
    p.funasrItn = params.value("funasrItn", p.funasrItn);
    std::vector<std::string> hotwords;
    if (preset.hotwordsSupport && settings.contains("hotwords")) {
        for (const auto &word : settings.at("hotwords")) {
            if (word.is_string()) {
                auto text = word.get<std::string>();
                const auto first = text.find_first_not_of(" \t\r\n");
                if (first != std::string::npos) {
                    const auto last = text.find_last_not_of(" \t\r\n");
                    hotwords.push_back(text.substr(first, last - first + 1));
                }
            }
        }
    }
    auto result =
        core::makeAsrConfig(preset, std::move(modelsDir), std::move(hotwords));
    if (!result) {
        throw std::invalid_argument(result.error());
    }
    return std::move(*result);
}
} // namespace zenny::core
