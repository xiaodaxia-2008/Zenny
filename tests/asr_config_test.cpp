#include "core/asr_config_json.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("CLI and typed ASR presets use the same configuration mapping",
          "[asr]")
{
    zenny::AsrPreset preset;
    preset.type = "FunASRNano";
    preset.hotwordsSupport = true;
    preset.modelDirName = "test-model";
    preset.files = {{"tokensFile", "tokens.txt"},
                    {"funasrLlmFile", "model.onnx"}};
    preset.params.language = "en";
    preset.params.funasrMaxNewTokens = 64;
    const auto coreConfig =
        zenny::core::makeAsrConfig(preset, "models", {"词汇"});
    REQUIRE(coreConfig);
    nlohmann::json document;
    document["settings"] = {{"asrProviderId", "test"},
                            {"hotwords", {"  词汇  ", " "}}};
    document["asrPresets"]["test"] = {
        {"type", preset.type},
        {"modelDirName", preset.modelDirName},
        {"hotwordsSupport", true},
        {"files", preset.files},
        {"params", {{"language", "en"}, {"funasrMaxNewTokens", 64}}}};

    const auto cliConfig = zenny::core::asrConfigFromJson(document, "models");
    REQUIRE(cliConfig.model == coreConfig->model);
    REQUIRE(cliConfig.modelsDir == coreConfig->modelsDir);
    REQUIRE(cliConfig.modelDirName == coreConfig->modelDirName);
    REQUIRE(cliConfig.files.tokens == coreConfig->files.tokens);
    REQUIRE(cliConfig.files.funAsrLlm == coreConfig->files.funAsrLlm);
    REQUIRE(cliConfig.language == coreConfig->language);
    REQUIRE(cliConfig.funAsrMaxNewTokens == coreConfig->funAsrMaxNewTokens);
    REQUIRE(cliConfig.hotwords == coreConfig->hotwords);
    document["asrPresets"]["test"]["hotwordsSupport"] = false;
    REQUIRE(
        zenny::core::asrConfigFromJson(document, "models").hotwords.empty());
    preset.type = "unknown";
    REQUIRE_FALSE(zenny::core::makeAsrConfig(preset, "models", {}));
}
