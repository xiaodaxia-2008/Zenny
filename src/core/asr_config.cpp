#include "asr_config.h"

namespace zenny::core
{
std::expected<AsrConfig, std::string>
makeAsrConfig(const AsrPreset &preset, std::filesystem::path modelsDir,
              std::vector<std::string> hotwords)
{
    AsrConfig result;
    if (preset.type == "SenseVoice") {
        result.model = AsrModel::SenseVoice;
    }
    else if (preset.type == "FunASRNano") {
        result.model = AsrModel::FunAsrNano;
    }
    else if (preset.type == "StreamingParaformer") {
        result.model = AsrModel::StreamingParaformer;
    }
    else {
        return std::unexpected("unsupported ASR model type: " + preset.type);
    }
    result.modelsDir = std::move(modelsDir);
    result.modelDirName = preset.modelDirName;
    const auto file = [&](const char *key) -> std::string {
        const auto it = preset.files.find(key);
        return it == preset.files.end() ? std::string{} : it->second;
    };
    result.files.tokens = file("tokensFile");
    result.files.encoder = file("encoderFile");
    result.files.decoder = file("decoderFile");
    result.files.senseVoiceModel = file("senseVoiceModelFile");
    result.files.funAsrEncoderAdaptor = file("funasrEncoderAdaptorFile");
    result.files.funAsrLlm = file("funasrLlmFile");
    result.files.funAsrEmbedding = file("funasrEmbeddingFile");
    result.files.funAsrTokenizer = file("funasrTokenizerFile");
    result.files.punctuationModel = file("punctuationModelFile");
    const auto &p = preset.params;
    result.sampleRate = p.sampleRate;
    result.featureDim = p.featureDim;
    result.numThreads = p.numThreads;
    result.language = p.language;
    result.modelingUnit = p.modelingUnit;
    result.senseVoiceUseItn = p.senseVoiceUseItn;
    result.funAsrSystemPrompt = p.funasrSystemPrompt;
    result.funAsrUserPrompt = p.funasrUserPrompt;
    result.funAsrMaxNewTokens = p.funasrMaxNewTokens;
    result.funAsrTemperature = static_cast<float>(p.funasrTemperature);
    result.funAsrTopP = static_cast<float>(p.funasrTopP);
    result.funAsrSeed = p.funasrSeed;
    result.funAsrItn = p.funasrItn;
    result.hotwords = std::move(hotwords);
    return result;
}
} // namespace zenny::core
