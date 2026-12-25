#pragma once

#include "text_filter.h"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace zenny
{
struct AsrPresetParams
{
    int sampleRate = 16000;
    int featureDim = 80;
    int numThreads = 2;
    std::string modelingUnit = "cjkchar";
    double hotwordsScore = 1.5;
    std::string language = "zh";
    bool senseVoiceUseItn = true;
    std::string funasrSystemPrompt;
    std::string funasrUserPrompt;
    int funasrMaxNewTokens = 128;
    double funasrTemperature = 1e-6;
    double funasrTopP = 0.8;
    int funasrSeed = 42;
    bool funasrItn = true;
};

struct AsrPreset
{
    std::string id;
    std::string name;
    std::string type;
    std::string languages;
    std::string modelDirName;
    std::string url;
    int64_t size = 0;
    int paramCount = 0;
    bool streamingSupport = false;
    bool hotwordsSupport = false;
    AsrPresetParams params;
    std::map<std::string, std::string> files;

    // Resolved at runtime
    std::string resolvedModelDir;
    std::map<std::string, std::string> resolvedFiles;
    std::string hotwordsText;
};

struct LlmModelPrice
{
    double inputPer1M = 0;
    double outputPer1M = 0;
    double cacheHitInputPer1M = 0;
    double cacheMissInputPer1M = 0;
};

struct LlmModel
{
    std::string name;
    std::string url;
    std::string fileName;
    int64_t size = 0;
    LlmModelPrice price;
};

struct LlmPreset
{
    std::string id;
    std::string name;
    std::string endpoint;
    std::string apiKey;
    std::string currentModel;
    std::map<std::string, LlmModel> models;
    bool managedLocalService = false;
    int localServicePort = 0;
    int localServiceMaxHealthAttempts = 0;
    std::map<std::string, std::string> localServiceArchiveUrl;
};

struct OcrPreset
{
    std::string id;
    std::string name;
    std::string type;
};

struct AppSettings
{
    std::string language = "system";
    std::string theme = "system";
    bool startMinimized = false;
    std::vector<std::string> hotwords;
    std::vector<core::RegexReplacementRule> regexReplacements;
    std::string asrProviderId;
    std::string ocrProviderId;
    std::string llmProviderId;
    std::string llmSystemPrompt;
    std::string llmUserPrompt;
    int llmHistoryRounds = 20;
    bool assistantZennyTools = true;
    bool assistantShellTool = false;
    std::string assistantShellApproval = "ask";
    std::string assistantReasoningEffort = "default";
    std::string activeMode = "asr_llm_ocr";
    std::string triggerHotkey = "Ctrl+Alt+Space";
    std::string revisionHotkey;
    std::string screenshotHotkey = "Ctrl+Alt+A";
    std::string screenshotFormat = "webp";
    std::string recordingQuality = "medium";
    std::string recordingCodec = "h264";
    std::string recordingAudioSource = "none";
    bool recordingMouseHighlight = false;
    bool recordingKeyboardDisplay = false;
    bool voiceControlKeywordsEnabled = true;
    std::string voiceStopAsrKeyword = "结束录音";
    std::string voiceStopLlmKeyword = "结束录音并整理";
    std::string voiceStopOcrLlmKeyword = "结束录音并修复";
    std::string voiceSendKeyword = "发送出去";
    bool wakeWordEnabled = false;
    std::string wakeWordLanguage = "zh";
    std::string wakeWord = "开始录音";
    std::string wakeWordModelDirName =
        "sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01";
    std::string wakeWordModelUrl =
        "https://github.com/k2-fsa/sherpa-onnx/releases/download/kws-models/"
        "sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01.tar.bz2";
    bool useClipboard = false;
    bool copyToClipboard = false;
    bool restoreClipboard = true;
    bool saveOcrScreenshot = false;
    bool preferAccessibilityOverOcr = true;
    bool ocrEnglishWordsOnly = false;
    bool saveAsrAudio = false;
    int pasteDelayMs = 200;
    double overlayOpacity = 0.8;
    bool overlayPositionSaved = false;
    int overlayPositionX = 0;
    int overlayPositionY = 0;
    bool apiServerEnabled = false;
    std::string apiServerHost = "127.0.0.1";
    int apiServerPort = 8766;
    std::string apiServerApiKey;
    std::string ttsProvider = "edge";
    std::string ttsEdgeVoice = "zh-CN-XiaoxiaoNeural";
    std::string ttsMeloModelDirName = "vits-melo-tts-zh_en";
    std::string ttsMeloModelUrl =
        "https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/"
        "vits-melo-tts-zh_en.tar.bz2";
    int64_t ttsMeloModelSize = 167006755;
};

struct AppConfigData
{
    AppSettings settings;
    std::map<std::string, AsrPreset> asrPresets;
    std::map<std::string, LlmPreset> llmPresets;
    std::map<std::string, OcrPreset> ocrPresets;
};
} // namespace zenny
