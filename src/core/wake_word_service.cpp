#include "wake_word_service.h"

#include "hanzi_ppinyin_data.h"
#include "miniaudio_capture.h"

#include <sherpa-onnx/c-api/c-api.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace zenny::core
{
namespace
{
std::string pathToUtf8(const std::filesystem::path &path)
{
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
}

struct KwsModelFiles
{
    std::filesystem::path encoder;
    std::filesystem::path decoder;
    std::filesystem::path joiner;
    std::filesystem::path tokens;
};

std::optional<KwsModelFiles>
findKwsModelFiles(const std::filesystem::path &modelDir)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(modelDir, ec)) {
        return std::nullopt;
    }
    KwsModelFiles files;
    const auto tokens = modelDir / "tokens.txt";
    if (!std::filesystem::is_regular_file(tokens, ec)) {
        return std::nullopt;
    }
    files.tokens = tokens;

    auto pickBest = [](std::filesystem::path &slot,
                       const std::filesystem::path &candidate,
                       bool preferInt8) {
        if (slot.empty()) {
            slot = candidate;
            return;
        }
        const auto name = candidate.filename().string();
        const bool isInt8 = name.find(".int8.onnx") != std::string::npos;
        if (isInt8 == preferInt8) {
            slot = candidate;
        }
    };

    for (const auto &entry : std::filesystem::directory_iterator(modelDir, ec))
    {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const auto name = entry.path().filename().string();
        if (!name.ends_with(".onnx")) {
            continue;
        }
        if (name.starts_with("encoder")) {
            pickBest(files.encoder, entry.path(), true);
        }
        else if (name.starts_with("decoder")) {
            pickBest(files.decoder, entry.path(), false);
        }
        else if (name.starts_with("joiner")) {
            pickBest(files.joiner, entry.path(), true);
        }
    }
    if (files.encoder.empty() || files.decoder.empty() || files.joiner.empty())
    {
        return std::nullopt;
    }
    return files;
}

const std::unordered_map<std::uint32_t, std::string_view> &hanziPinyinMap()
{
    static const auto *map = [] {
        auto *m = new std::unordered_map<std::uint32_t, std::string_view>();
        m->reserve(22000);
        for (const std::string_view data : kHanziPinyinChunks) {
            std::size_t pos = 0;
            while (pos < data.size()) {
                std::size_t lineEnd = data.find('\n', pos);
                if (lineEnd == std::string_view::npos) {
                    lineEnd = data.size();
                }
                auto line = data.substr(pos, lineEnd - pos);
                if (!line.empty() && line.back() == '\r') {
                    line.remove_suffix(1);
                }
                if (const auto tab = line.find('\t');
                    tab != std::string_view::npos && tab > 0)
                {
                    std::uint32_t cp = 0;
                    bool valid = true;
                    for (const char ch : line.substr(0, tab)) {
                        cp <<= 4;
                        if (ch >= '0' && ch <= '9') {
                            cp |= static_cast<std::uint32_t>(ch - '0');
                        }
                        else if (ch >= 'A' && ch <= 'F') {
                            cp |= static_cast<std::uint32_t>(ch - 'A' + 10);
                        }
                        else if (ch >= 'a' && ch <= 'f') {
                            cp |= static_cast<std::uint32_t>(ch - 'a' + 10);
                        }
                        else {
                            valid = false;
                            break;
                        }
                    }
                    if (valid && tab + 1 < line.size()) {
                        m->emplace(cp, line.substr(tab + 1));
                    }
                }
                pos = lineEnd + 1;
            }
        }
        return m;
    }();
    return *map;
}

std::optional<std::string> convertPhraseToKwsRule(std::string_view phrase)
{
    const auto &pinyinMap = hanziPinyinMap();
    std::string tokens;
    std::size_t i = 0;
    while (i < phrase.size()) {
        const auto b0 = static_cast<unsigned char>(phrase[i]);
        std::uint32_t cp = 0;
        std::size_t len = 1;
        if (b0 < 0x80) {
            cp = b0;
        }
        else if ((b0 & 0xE0) == 0xC0 && i + 1 < phrase.size()) {
            cp = ((b0 & 0x1FU) << 6) |
                 (static_cast<unsigned char>(phrase[i + 1]) & 0x3FU);
            len = 2;
        }
        else if ((b0 & 0xF0) == 0xE0 && i + 2 < phrase.size()) {
            cp = ((b0 & 0x0FU) << 12) |
                 ((static_cast<unsigned char>(phrase[i + 1]) & 0x3FU) << 6) |
                 (static_cast<unsigned char>(phrase[i + 2]) & 0x3FU);
            len = 3;
        }
        else if ((b0 & 0xF8) == 0xF0 && i + 3 < phrase.size()) {
            cp = ((b0 & 0x07U) << 18) |
                 ((static_cast<unsigned char>(phrase[i + 1]) & 0x3FU) << 12) |
                 ((static_cast<unsigned char>(phrase[i + 2]) & 0x3FU) << 6) |
                 (static_cast<unsigned char>(phrase[i + 3]) & 0x3FU);
            len = 4;
        }
        else {
            return std::nullopt;
        }
        i += len;

        if (cp == ' ' || cp == '\t' || cp == '_') {
            continue;
        }
        if (cp >= 'A' && cp <= 'Z') {
            if (!tokens.empty()) {
                tokens += ' ';
            }
            tokens.push_back(static_cast<char>(cp));
            continue;
        }
        if (cp >= 'a' && cp <= 'z') {
            if (!tokens.empty()) {
                tokens += ' ';
            }
            tokens.push_back(static_cast<char>(cp - 'a' + 'A'));
            continue;
        }
        if (const auto it = pinyinMap.find(cp); it != pinyinMap.end()) {
            if (!tokens.empty()) {
                tokens += ' ';
            }
            tokens.append(it->second);
            continue;
        }
        return std::nullopt;
    }
    if (tokens.empty()) {
        return std::nullopt;
    }
    tokens += " @";
    tokens.append(phrase);
    return tokens;
}

std::unordered_set<std::string>
loadTokenSet(const std::filesystem::path &tokensPath)
{
    std::unordered_set<std::string> tokens;
    std::ifstream in(tokensPath, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const auto sp = line.find_first_of(" \t");
        const auto tok = (sp == std::string::npos) ? line : line.substr(0, sp);
        if (!tok.empty() && tok.front() != '<') {
            tokens.insert(tok);
        }
    }
    return tokens;
}

std::optional<std::string>
convertEnglishPhraseToKwsRule(std::string_view phrase,
                              const std::unordered_set<std::string> &tokenSet)
{
    std::vector<std::string> pieces;
    std::size_t pos = 0;
    while (pos < phrase.size()) {
        while (
            pos < phrase.size() &&
            (phrase[pos] == ' ' || phrase[pos] == '\t' || phrase[pos] == '_'))
        {
            ++pos;
        }
        if (pos >= phrase.size()) {
            break;
        }
        std::size_t end = pos;
        while (end < phrase.size() && phrase[end] != ' ' &&
               phrase[end] != '\t' && phrase[end] != '_')
        {
            ++end;
        }
        std::string word = "\xE2\x96\x81";
        for (std::size_t k = pos; k < end; ++k) {
            const char c = phrase[k];
            if (c >= 'a' && c <= 'z') {
                word.push_back(static_cast<char>(c - 'a' + 'A'));
            }
            else if ((c >= 'A' && c <= 'Z') || c == '\'') {
                word.push_back(c);
            }
            else {
                return std::nullopt;
            }
        }
        std::size_t wi = 0;
        while (wi < word.size()) {
            std::size_t bestLen = 0;
            for (std::size_t cand = word.size() - wi; cand >= 1; --cand) {
                const auto sub = word.substr(wi, cand);
                if (tokenSet.contains(sub)) {
                    bestLen = cand;
                    pieces.push_back(sub);
                    break;
                }
            }
            if (bestLen == 0) {
                return std::nullopt;
            }
            wi += bestLen;
        }
        pos = end;
    }
    if (pieces.empty()) {
        return std::nullopt;
    }
    std::string out;
    for (const auto &p : pieces) {
        if (!out.empty()) {
            out += ' ';
        }
        out += p;
    }
    out += " @";
    out.append(phrase);
    return out;
}

std::string buildKeywordsBuffer(std::string_view raw, std::string_view language,
                                const std::filesystem::path &tokensPath)
{
    static constexpr std::array<std::string_view, 6> kSeparators = {
        "\n", ",", "，", "、", ";", "；"};
    static constexpr std::array<std::string_view, 4> kSpaces = {" ", "\t", "\r",
                                                                "　"};
    const auto trimSpaces = [](std::string_view sv) {
        while (!sv.empty()) {
            bool stripped = false;
            for (const auto sp : kSpaces) {
                if (sv.starts_with(sp)) {
                    sv.remove_prefix(sp.size());
                    stripped = true;
                }
                if (sv.ends_with(sp)) {
                    sv.remove_suffix(sp.size());
                    stripped = true;
                }
            }
            if (!stripped) {
                break;
            }
        }
        return sv;
    };

    std::string buf;
    const auto appendLine = [&](std::string_view line) {
        if (!buf.empty()) {
            buf += '\n';
        }
        buf.append(line);
    };

    const bool isEnglish = (language == "en");
    const auto tokenSet = isEnglish ? loadTokenSet(tokensPath)
                                    : std::unordered_set<std::string>{};

    std::size_t pos = 0;
    while (pos <= raw.size()) {
        std::size_t next = raw.size();
        std::size_t sepLen = 0;
        for (const auto sep : kSeparators) {
            if (const auto found = raw.find(sep, pos);
                found != std::string_view::npos && found < next)
            {
                next = found;
                sepLen = sep.size();
            }
        }
        const auto token = trimSpaces(raw.substr(pos, next - pos));
        if (!token.empty()) {
            if (token.find('@') != std::string_view::npos) {
                appendLine(token);
            }
            else if (isEnglish) {
                if (auto converted =
                        convertEnglishPhraseToKwsRule(token, tokenSet))
                {
                    appendLine(*converted);
                }
            }
            else {
                bool matchedPreset = false;
                for (const auto &preset : wakeWordPresets()) {
                    if (token == preset.label) {
                        appendLine(preset.keywordRule);
                        matchedPreset = true;
                        break;
                    }
                }
                if (!matchedPreset) {
                    if (auto converted = convertPhraseToKwsRule(token)) {
                        appendLine(*converted);
                    }
                }
            }
        }
        if (sepLen == 0) {
            break;
        }
        pos = next + sepLen;
    }

    if (buf.empty()) {
        if (isEnglish) {
            if (auto fallback =
                    convertEnglishPhraseToKwsRule("START RECORDING", tokenSet))
            {
                buf = std::move(*fallback);
            }
        }
        if (buf.empty()) {
            buf = std::string(wakeWordPresets().front().keywordRule);
        }
    }
    return buf;
}
} // namespace

WakeWordModelSpec wakeWordModelSpec(std::string_view language)
{
    if (language == "en") {
        return {
            "en",
            "sherpa-onnx-kws-zipformer-gigaspeech-3.3M-2024-01-01",
            "https://github.com/k2-fsa/sherpa-onnx/releases/download/"
            "kws-models/"
            "sherpa-onnx-kws-zipformer-gigaspeech-3.3M-2024-01-01.tar.bz2",
        };
    }
    return {
        "zh",
        "sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01",
        "https://github.com/k2-fsa/sherpa-onnx/releases/download/"
        "kws-models/"
        "sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01.tar.bz2",
    };
}

const std::vector<WakeWordPreset> &wakeWordPresets()
{
    static const std::vector<WakeWordPreset> kPresets = {
        {"开始录音", "k āi sh ǐ l ù y īn @开始录音"},
        {"开始输入", "k āi sh ǐ sh ū r ù @开始输入"},
        {"你好小智", "n ǐ h ǎo x iǎo zh ì @你好小智"},
        {"小智小智", "x iǎo zh ì x iǎo zh ì @小智小智"},
        {"语音输入", "y ǔ y īn sh ū r ù @语音输入"},
        {"唤醒输入", "h uàn x ǐng sh ū r ù @唤醒输入"},
    };
    return kPresets;
}

bool isWakeWordModelInstalled(const std::filesystem::path &modelDir)
{
    return findKwsModelFiles(modelDir).has_value();
}

struct WakeWordService::Impl
{
    mutable std::mutex stateMutex;
    std::mutex queueMutex;
    std::condition_variable queueCv;
    std::vector<std::int16_t> pendingSamples;
    bool stopping = false;
    bool running = false;
    std::filesystem::path modelDir;
    std::string wakeWord;

    MiniaudioCapture capture;
    const SherpaOnnxKeywordSpotter *spotter = nullptr;
    const SherpaOnnxOnlineStream *stream = nullptr;
    std::jthread worker;

    void cleanupLocked()
    {
        capture.stop();
        {
            std::lock_guard queueLock(queueMutex);
            stopping = true;
        }
        queueCv.notify_all();
        if (worker.joinable()) {
            worker.join();
        }
        {
            std::lock_guard queueLock(queueMutex);
            pendingSamples.clear();
            stopping = false;
        }
        if (stream) {
            SherpaOnnxDestroyOnlineStream(stream);
            stream = nullptr;
        }
        if (spotter) {
            SherpaOnnxDestroyKeywordSpotter(spotter);
            spotter = nullptr;
        }
        running = false;
    }
};

WakeWordService::WakeWordService() : m_impl(std::make_unique<Impl>())
{
}

WakeWordService::~WakeWordService()
{
    stop();
}

std::expected<void, std::string>
WakeWordService::start(const std::filesystem::path &modelDir,
                       std::string_view wakeWord, std::string_view language,
                       std::function<void(std::string_view)> onDetected)
{
    std::lock_guard lock(m_impl->stateMutex);
    m_impl->cleanupLocked();

    const auto files = findKwsModelFiles(modelDir);
    if (!files) {
        return std::unexpected("wake word model is not installed");
    }

    const std::string encoder = pathToUtf8(files->encoder);
    const std::string decoder = pathToUtf8(files->decoder);
    const std::string joiner = pathToUtf8(files->joiner);
    const std::string tokens = pathToUtf8(files->tokens);
    const std::string keywordsBuf =
        buildKeywordsBuffer(wakeWord, language, files->tokens);

    SherpaOnnxKeywordSpotterConfig config{};
    std::memset(&config, 0, sizeof(config));
    config.feat_config.sample_rate = 16000;
    config.feat_config.feature_dim = 80;
    config.model_config.transducer.encoder = encoder.c_str();
    config.model_config.transducer.decoder = decoder.c_str();
    config.model_config.transducer.joiner = joiner.c_str();
    config.model_config.tokens = tokens.c_str();
    config.model_config.num_threads = 1;
    config.model_config.provider = "cpu";
    config.max_active_paths = 4;
    config.num_trailing_blanks = 1;
    config.keywords_score = 3.0F;
    config.keywords_threshold = 0.1F;
    config.keywords_buf = keywordsBuf.c_str();
    config.keywords_buf_size = static_cast<int32_t>(keywordsBuf.size());

    const auto *spotter = SherpaOnnxCreateKeywordSpotter(&config);
    if (!spotter) {
        return std::unexpected("failed to initialize keyword spotter");
    }
    const auto *stream = SherpaOnnxCreateKeywordStream(spotter);
    if (!stream) {
        SherpaOnnxDestroyKeywordSpotter(spotter);
        return std::unexpected("failed to create keyword stream");
    }

    m_impl->spotter = spotter;
    m_impl->stream = stream;
    m_impl->modelDir = modelDir;
    m_impl->wakeWord = std::string(wakeWord);

    const auto ec = m_impl->capture.start(
        16000, 1, [impl = m_impl.get()](std::span<const std::int16_t> data) {
            std::lock_guard queueLock(impl->queueMutex);
            if (!impl->stopping) {
                impl->pendingSamples.insert(impl->pendingSamples.end(),
                                            data.begin(), data.end());
                impl->queueCv.notify_one();
            }
        });
    if (ec) {
        m_impl->cleanupLocked();
        return std::unexpected("wake word mic capture failed: " + ec.message());
    }

    m_impl->running = true;
    m_impl->worker = std::jthread([impl = m_impl.get(),
                                   onDetected = std::move(onDetected)] {
        std::vector<std::int16_t> chunk;
        std::vector<float> floats;
        while (true) {
            {
                std::unique_lock queueLock(impl->queueMutex);
                impl->queueCv.wait(queueLock, [&] {
                    return impl->stopping || !impl->pendingSamples.empty();
                });
                if (impl->stopping) {
                    break;
                }
                chunk.swap(impl->pendingSamples);
            }
            if (chunk.empty()) {
                continue;
            }
            floats.resize(chunk.size());
            for (std::size_t i = 0; i < chunk.size(); ++i) {
                floats[i] = static_cast<float>(chunk[i]) / 32768.0F;
            }
            chunk.clear();

            SherpaOnnxOnlineStreamAcceptWaveform(
                impl->stream, 16000, floats.data(),
                static_cast<int32_t>(floats.size()));
            while (SherpaOnnxIsKeywordStreamReady(impl->spotter, impl->stream))
            {
                SherpaOnnxDecodeKeywordStream(impl->spotter, impl->stream);
                const auto *result =
                    SherpaOnnxGetKeywordResult(impl->spotter, impl->stream);
                if (result && result->keyword && result->keyword[0] != '\0') {
                    std::string detected(result->keyword);
                    SherpaOnnxDestroyKeywordResult(result);
                    SherpaOnnxResetKeywordStream(impl->spotter, impl->stream);
                    if (onDetected) {
                        onDetected(detected);
                    }
                    break;
                }
                if (result) {
                    SherpaOnnxDestroyKeywordResult(result);
                }
            }
        }
    });

    return {};
}

void WakeWordService::stop()
{
    std::lock_guard lock(m_impl->stateMutex);
    m_impl->cleanupLocked();
}

bool WakeWordService::running() const
{
    std::lock_guard lock(m_impl->stateMutex);
    return m_impl->running;
}

std::filesystem::path WakeWordService::activeModelDir() const
{
    std::lock_guard lock(m_impl->stateMutex);
    return m_impl->modelDir;
}

std::string WakeWordService::activeWakeWord() const
{
    std::lock_guard lock(m_impl->stateMutex);
    return m_impl->wakeWord;
}
} // namespace zenny::core
