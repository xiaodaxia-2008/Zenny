#include "../src/gui/core_offline_speech_recognizer.h"
#include "../src/gui/core_streaming_speech_recognizer.h"

#include <QCoreApplication>
#include <QFile>
#include <QThread>
#include <stdexcept>

namespace zenny
{
SpeechRecognizer::SpeechRecognizer(QObject *parent) : QObject(parent)
{
}

SpeechRecognizer::~SpeechRecognizer() = default;
} // namespace zenny

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc != 2 && argc != 3) {
        return 1;
    }
    const auto root = std::filesystem::u8path(argv[1]);
    zenny::core::AsrConfig config;
    config.modelsDir = root / "models";
    config.modelDirName =
        "sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17";
    config.files.tokens = "tokens.txt";
    config.files.senseVoiceModel = "model.int8.onnx";
    if (!std::filesystem::exists(config.modelsDir / config.modelDirName /
                                 "model.int8.onnx"))
    {
        return 77;
    }
    QFile wav(QString::fromUtf8(
        (config.modelsDir / config.modelDirName / "test_wavs/zh.wav")
            .string()));
    if (!wav.open(QIODevice::ReadOnly)) {
        return 77;
    }
    const auto all = wav.readAll();
    const auto marker = all.indexOf("data");
    if (marker < 0 || marker + 8 >= all.size()) {
        throw std::runtime_error("invalid test WAV");
    }
    const QByteArray pcm = all.mid(marker + 8);
    zenny::CoreOfflineSpeechRecognizer recognizer(config);
    if (!recognizer.start()) {
        throw std::runtime_error("cannot initialize recognizer");
    }
    QString partial, final;
    int finals = 0;
    QObject::connect(&recognizer, &zenny::SpeechRecognizer::resultChanged,
                     [&](const QString &text, bool done) {
                         if (done) {
                             final = text;
                             ++finals;
                         }
                         else {
                             partial = text;
                         }
                     });
    for (int i = 0; i < 4; ++i) {
        recognizer.acceptPcm16(pcm, 16000, 1);
    }
    if (partial.isEmpty()) {
        throw std::runtime_error("missing intermediate result");
    }
    recognizer.finish();
    if (final.isEmpty() || finals != 1 || final.size() < partial.size()) {
        throw std::runtime_error("missing final result");
    }
    recognizer.acceptPcm16(pcm, 16000, 1);
    recognizer.resetStream();
    final = "stale";
    recognizer.finish();
    if (!final.isEmpty() || finals != 2) {
        throw std::runtime_error("reset did not clear the session");
    }
    recognizer.stop();
    if (recognizer.isRunning()) {
        return 1;
    }
    if (argc == 3) {
        zenny::core::AsrConfig online;
        online.model = zenny::core::AsrModel::StreamingParaformer;
        online.modelsDir = std::filesystem::u8path(argv[2]);
        online.modelDirName =
            "sherpa-onnx-streaming-paraformer-bilingual-zh-en-punct-int8";
        online.files.tokens = "tokens.txt";
        online.files.encoder = "encoder.int8.onnx";
        online.files.decoder = "decoder.int8.onnx";
        online.files.punctuationModel = "model.int8.onnx";
        if (!std::filesystem::exists(online.modelsDir / online.modelDirName /
                                     online.files.encoder))
        {
            return 77;
        }
        zenny::CoreStreamingSpeechRecognizer streaming(online);
        if (!streaming.start()) {
            throw std::runtime_error("cannot initialize streaming recognizer");
        }
        QString live, completed;
        QObject::connect(&streaming, &zenny::SpeechRecognizer::resultChanged,
                         [&](const QString &text, bool done) {
                             if (done) {
                                 completed = text;
                             }
                             else {
                                 live = text;
                             }
                         });
        streaming.acceptPcm16(pcm, 16000, 1);
        streaming.finish();
        if (live.isEmpty() || completed.isEmpty()) {
            throw std::runtime_error("missing streaming result");
        }
        streaming.resetStream();
        streaming.acceptPcm16(pcm, 16000, 1);
        completed.clear();
        streaming.finish();
        if (completed.isEmpty()) {
            throw std::runtime_error("stream reset failed");
        }
    }
    return 0;
}
