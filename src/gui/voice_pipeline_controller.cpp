#include "voice_pipeline_controller.h"
#include "app_config.h"
#include "audio_utils.h"
#include "llm_post_processor.h"
#include "logging.h"
#include "ocr_recognizer.h"
#include "platform_utils.h"
#include "speech_recognizer.h"
#include "utils.h"
#include "voice_hotkey.h"
#include "voice_overlay.h"

#include <QApplication>
#include <QCoreApplication>
#include <QCoro/QCoroFuture>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QMetaObject>
#include <QPointer>
#include <QPromise>
#include <QThread>

#include <ranges>

namespace
{

void saveOcrDebugImage(const QImage &image)
{
    if (image.isNull()) {
        return;
    }

    const QString dir = QDir(zenny::appDataDir()).filePath("ocr_images");
    QDir().mkpath(dir);
    const QString timestamp =
        QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss-zzz");
    const QString path =
        QDir(dir).filePath(QString("ocr-context-%1.png").arg(timestamp));

    if (image.save(path, "PNG")) {
        SPDLOG_DEBUG("OCR context screenshot saved: {}", path);
    }
    else {
        SPDLOG_WARN("OCR context screenshot save failed: {}", path);
    }
}

QString hotwordsText()
{
    const auto &hotwords = zenny::appConfig().settings.hotwords;
    return QString::fromStdString(hotwords | std::views::join_with('\n') |
                                  std::ranges::to<std::string>());
}

void saveAsrAudio(const QByteArray &pcm16, int sampleRate, int channels)
{
    if (pcm16.isEmpty()) {
        return;
    }

    const QString dir = QDir(zenny::appDataDir()).filePath("asr_audios");
    QDir().mkpath(dir);
    const QString timestamp =
        QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss-zzz");
    const QString path =
        QDir(dir).filePath(QString("asr-%1.m4a").arg(timestamp));

    zenny::savePcm16ToM4a(pcm16, sampleRate, channels, path);
}

} // namespace

// ── VoicePipelineController ─────────────────────────────────────────

namespace zenny
{

PipelineMode pipelineModeFromString(const std::string &s)
{
    if (s == "asr_only") {
        return PipelineMode::AsrOnly;
    }
    if (s == "asr_llm") {
        return PipelineMode::AsrLlm;
    }
    if (s == "asr_llm_ocr") {
        return PipelineMode::AsrLlmOcr;
    }
    return PipelineMode::AsrLlmOcr;
}

std::string pipelineModeToString(PipelineMode mode)
{
    switch (mode) {
    case PipelineMode::AsrOnly:
        return "asr_only";
    case PipelineMode::AsrLlm:
        return "asr_llm";
    case PipelineMode::AsrLlmOcr:
        return "asr_llm_ocr";
    }
    return "asr_llm_ocr";
}

QString pipelineModeDisplayName(PipelineMode mode)
{
    switch (mode) {
    case PipelineMode::AsrOnly:
        return QStringLiteral("🎙");
    case PipelineMode::AsrLlm:
        return QStringLiteral("🎙✨");
    case PipelineMode::AsrLlmOcr:
        return QStringLiteral("🎙✨📄");
    }
    return {};
}

static VoicePipelineController *s_instance = nullptr;

VoicePipelineController *VoicePipelineController::instance()
{
    return s_instance;
}

void VoicePipelineController::reregisterTriggerHotkey()
{
    if (m_hotkey) {
        m_hotkey->reregisterTriggerShortcut();
    }
}

void VoicePipelineController::reregisterRevisionHotkey()
{
    if (m_hotkey) {
        m_hotkey->reregisterRevisionShortcut();
    }
}

void VoicePipelineController::reregisterModeSwitchHotkey()
{
    if (m_hotkey) {
        m_hotkey->reregisterModeSwitchShortcut();
    }
}

void VoicePipelineController::cyclePipelineMode()
{
    switch (m_pipelineMode) {
    case PipelineMode::AsrOnly:
        m_pipelineMode = PipelineMode::AsrLlm;
        break;
    case PipelineMode::AsrLlm:
        m_pipelineMode = PipelineMode::AsrLlmOcr;
        break;
    case PipelineMode::AsrLlmOcr:
        m_pipelineMode = PipelineMode::AsrOnly;
        break;
    }
    appConfig().settings.activeMode = pipelineModeToString(m_pipelineMode);
    markConfigDirty();
    emit modeChanged(m_pipelineMode);
}

VoicePipelineController::VoicePipelineController(QObject *parent)
    : QObject(parent)
{
    s_instance = this;

    m_pipelineMode = pipelineModeFromString(appConfig().settings.activeMode);

    m_hotkey = std::make_unique<VoiceHotkey>();

    // Unified trigger: start/stop voice input with current active mode.
    connect(m_hotkey.get(), &VoiceHotkey::triggerActivated, this,
            &VoicePipelineController::onTriggerActivated);
    connect(m_hotkey.get(), &VoiceHotkey::revisionActivated, this,
            [this]() { executeRevision(); });

    // Mode switch: cycle mode — works globally at any time, no popup
    connect(m_hotkey.get(), &VoiceHotkey::modeSwitchActivated, this, [this]() {
        cyclePipelineMode();

        // Update mode text in overlay if recording
        if (m_overlay && m_overlay->isVisible()) {
            m_overlay->setModeText(pipelineModeDisplayName(m_pipelineMode));
        }

        SPDLOG_INFO("Pipeline mode switched to: {}",
                    pipelineModeToString(m_pipelineMode));
    });

    m_overlay = std::make_unique<VoiceOverlay>();
    m_llmPostProcessor = std::make_unique<LlmPostProcessor>();
    auto ocr = OcrRecognizer::createFromPreset(
        appConfig().ocrPresets.at(appConfig().settings.ocrProviderId));
    if (!ocr) {
        SPDLOG_WARN("OcrRecognizer: failed to create: {}", ocr.error());
    }
    else {
        m_ocrRecognizer = std::move(*ocr);
    }
}

VoicePipelineController::~VoicePipelineController()
{
    stopListening();
    unloadSpeechRecognitionModel();
    s_instance = nullptr;
}

// ── Pipeline ─────────────────────────────────────────────────────

void VoicePipelineController::onTriggerActivated()
{
    if (m_stage == PipelineStage::Recording ||
        m_stage == PipelineStage::Recognizing)
    {
        stopListening();
        return;
    }

    if (m_stage != PipelineStage::Idle) {
        return;
    }

    m_pipelineMode = pipelineModeFromString(appConfig().settings.activeMode);
    startListening();
}

QCoro::Task<void> VoicePipelineController::executeRevision()
{
    if (m_stage != PipelineStage::Idle) {
        STATUSBAR_WARN("{}",
                       tr("Cannot correct selected text while processing."));
        co_return;
    }

    setStage(PipelineStage::Polishing);

    m_overlay->setModeText(QStringLiteral("✨"));
    m_overlay->setPreviewText(tr("Correcting selected text with AI..."));
    m_overlay->startAnimation();
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);

    const SelectedTextSnapshot selection = readSelectedText();
    if (selection.text.trimmed().isEmpty()) {
        setStage(PipelineStage::Idle);
        STATUSBAR_WARN(
            "{}",
            tr("Could not copy selected text. Select text and try again."));
        co_return;
    }

    QString corrected;
    try {
        corrected = co_await m_llmPostProcessor->postProcess(selection.text, {},
                                                             hotwordsText());
    }
    catch (const std::exception &e) {
        SPDLOG_WARN("Focused-input revision failed: {}", e.what());
    }
    catch (...) {
        SPDLOG_WARN("Focused-input revision failed with unknown error");
    }

    if (corrected.trimmed().isEmpty() || corrected == selection.text) {
        setStage(PipelineStage::Idle);
        STATUSBAR_INFO("{}", tr("AI correction produced no changes."));
        co_return;
    }

    const auto &config = appConfig();
    const bool replaced = replaceSelectedText(
        selection, corrected.trimmed(), config.settings.useClipboard,
        config.settings.copyToClipboard, config.settings.restoreClipboard);
    setStage(PipelineStage::Idle);
    if (replaced) {
        STATUSBAR_INFO("{}", tr("AI correction inserted."));
    }
    else {
        STATUSBAR_WARN("{}", tr("Could not verify the selection; AI correction "
                                "was not inserted."));
    }
}

QCoro::Task<void> VoicePipelineController::executePipeline()
{
    const auto &config = appConfig();
    if (m_stage != PipelineStage::Idle) {
        STATUSBAR_INFO("{}", tr("Recognition is still processing."));
        co_return;
    }

    m_lastResult.clear();

    if (!m_recognizer) {
        STATUSBAR_WARN("{}",
                       tr("Speech recognition model not loaded yet. Please "
                          "wait or select a model."));
        co_return;
    }

    SPDLOG_INFO("executePipeline: mode={}", static_cast<int>(m_pipelineMode));

    // ── 1. Recording ──────────────────────────────────────────────
    setStage(PipelineStage::Recording);
    queueRecognizerReset();

    {
        auto result = startAudioCapture();
        if (!result) {
            STATUSBAR_ERROR("{}", result.error());
            setStage(PipelineStage::Idle);
            co_return;
        }
    }

    // Stage stays Recording while capturing audio.
    // For streaming models: onResult() now shows interim text during Recording.
    // For offline models: stopListening() transitions to Recognizing before
    // finish().

    QPromise<QString> resultPromise;
    resultPromise.start();
    auto future = resultPromise.future();
    m_finalResultPromise = &resultPromise;

    const QString finalText = co_await future;
    m_finalResultPromise = nullptr;

    const QString trimmedText = finalText.trimmed();
    if (trimmedText.isEmpty()) {
        SPDLOG_WARN("executePipeline: empty final text, aborting");
        setStage(PipelineStage::Idle);
        co_return;
    }

    // ── 3. Optional: OCR ──────────────────────────────────────────
    QString ocrContext;
    const bool ocrEnabled = m_pipelineMode == PipelineMode::AsrLlmOcr;
    if (ocrEnabled && m_ocrRecognizer && m_ocrRecognizer->isAvailable()) {
        setStage(PipelineStage::ReadingContext);

        const QImage image = m_ocrRecognizer->captureContextImage();
        if (!image.isNull()) {
            if (config.settings.saveOcrScreenshot) {
                saveOcrDebugImage(image);
            }
            ocrContext = co_await m_ocrRecognizer->recognizeText(image);
        }
        else {
            SPDLOG_WARN("OCR context skipped: no focused screenshot");
        }
    }

    // ── 4. Optional: LLM Polishing ────────────────────────────────
    QString result;
    const bool llmEnabled = m_pipelineMode != PipelineMode::AsrOnly;
    if (llmEnabled) {
        setStage(PipelineStage::Polishing);
        result = co_await m_llmPostProcessor->postProcess(
            trimmedText, ocrContext, hotwordsText());
    }
    else {
        result = trimmedText;
    }

    // ── 4b. Save ASR audio if enabled ───────────────────────────────
    if (config.settings.saveAsrAudio) {
        const QByteArray audio = std::move(m_capturedAudio);
        if (!audio.isEmpty()) {
            saveAsrAudio(audio, m_audioSampleRate, m_audioChannels);
        }
    }

    // ── 5. Commit ─────────────────────────────────────────────────
    {
        const QString committed = result.trimmed();
        if (!committed.isEmpty()) {
            // If the pipeline finished quickly (< pasteDelayMs since stop), the
            // foreground window may not have settled after the hotkey release.
            // Give it a brief pause before pasting.
            if (m_stopRequestedAt.hasExpired(config.settings.pasteDelayMs)) {
                SPDLOG_DEBUG("Pipeline took long enough (>={}ms), pasting "
                             "immediately",
                             config.settings.pasteDelayMs);
            }
            else {
                const auto wait =
                    config.settings.pasteDelayMs - m_stopRequestedAt.elapsed();
                SPDLOG_DEBUG("Pipeline finished quickly, waiting {}ms before "
                             "paste",
                             wait);
                QThread::msleep(static_cast<unsigned long>(wait));
            }
            pasteTextToActiveWindow(committed, config.settings.useClipboard,
                                    config.settings.copyToClipboard,
                                    config.settings.restoreClipboard);
            emit finalTextCommitted(committed);
            SPDLOG_INFO("emit final text signal: {}", committed);
        }
    }

    setStage(PipelineStage::Idle);
}

void VoicePipelineController::setStage(PipelineStage stage)
{
    if (m_stage == stage) {
        return;
    }
    m_stage = stage;

    switch (stage) {
    case PipelineStage::Idle:
        SPDLOG_DEBUG("Pipeline stage → Idle");
        m_overlay->stopAnimation();
        emit listeningChanged(false);
        break;
    case PipelineStage::Recording:
        SPDLOG_INFO("Pipeline stage → Recording");
        m_overlay->setModeText(pipelineModeDisplayName(m_pipelineMode));
        m_overlay->startAnimation();
        m_overlay->setPreviewText(tr("Recording..."));
        emit listeningChanged(true);
        break;
    case PipelineStage::Recognizing:
        SPDLOG_INFO("Pipeline stage → Recognizing");
        m_overlay->setPreviewText(tr("Recognizing..."));
        emit listeningChanged(true);
        break;
    case PipelineStage::ReadingContext:
        SPDLOG_INFO("Pipeline stage → ReadingContext");
        m_overlay->setPreviewText(tr("Reading focused input context..."));
        emit listeningChanged(false);
        break;
    case PipelineStage::Polishing:
        SPDLOG_INFO("Pipeline stage → Polishing");
        m_overlay->setPreviewText(tr("Post-processing recognition result..."));
        emit listeningChanged(false);
        break;
    case PipelineStage::ApiTranscribing:
        SPDLOG_INFO("Pipeline stage → ApiTranscribing");
        emit listeningChanged(false);
        break;
    }
}

// ── Result callback ───────────────────────────────────────────────

void VoicePipelineController::onResult(const QString &text, bool isFinal)
{
    // Final/interim results of an HTTP API transcription are handled by the
    // API request flow itself — never commit them as if from a mic session.
    if (m_stage == PipelineStage::ApiTranscribing) {
        return;
    }

    if (isFinal) {
        if (m_finalResultPromise && !m_finalResultPromise->isCanceled()) {
            m_finalResultPromise->addResult(text);
            m_finalResultPromise->finish();
            return;
        }
        emit finalTextCommitted(text.trimmed());
        setStage(PipelineStage::Idle);
        return;
    }

    // Show interim results during both Recording and Recognizing stages
    if ((m_stage == PipelineStage::Recording ||
         m_stage == PipelineStage::Recognizing) &&
        text != m_lastResult)
    {
        m_lastResult = text;
        if (m_overlay) {
            m_overlay->setPreviewText(text);
        }
    }
}

// ── Public API: external control ──────────────────────────────────

bool VoicePipelineController::startListening()
{
    if (m_stage != PipelineStage::Idle) {
        STATUSBAR_INFO("{}", tr("Recognition is still processing."));
        return false;
    }
    executePipeline();
    return true;
}

void VoicePipelineController::stopListening()
{
    if (m_stage != PipelineStage::Recording) {
        return;
    }
    m_stopRequestedAt.start();
    SPDLOG_INFO("VoicePipelineController: stop listening");

    if (!m_recognizer) {
        // No recognizer loaded — resolve empty and go idle
        if (m_finalResultPromise && !m_finalResultPromise->isCanceled()) {
            m_finalResultPromise->addResult(QString());
            m_finalResultPromise->finish();
        }
        setStage(PipelineStage::Idle);
        return;
    }

    stopAudioCapture();

    // Transition to Recognizing stage BEFORE the blocking finish() call
    // so the overlay icon/text update is visible.
    setStage(PipelineStage::Recognizing);
    m_overlay->setPreviewText(tr("Recognizing..."));
    // Capture has stopped, so all audio deliveries have already been posted
    // to this object. Queue finish behind them without entering a nested event
    // loop; each delivery queues its audio to the recognizer first.
    QMetaObject::invokeMethod(
        this, [this] { queueRecognizerFinish(); }, Qt::QueuedConnection);
}

// ── Audio capture ────────────────────────────────────────────────

std::expected<void, QString> VoicePipelineController::startAudioCapture()
{
    if (m_audioCapture) {
        return {};
    }

    m_capturedAudio.clear();
    m_audioSampleRate = 16000;
    m_audioChannels = 1;
    const QPointer<VoicePipelineController> self(this);
    auto capture = std::make_unique<core::RecordingService>();
    core::RecordingOptions options;
    options.sampleRate = m_audioSampleRate;
    options.channels = m_audioChannels;
    options.maxSamples = std::nullopt;
    options.retainSamples = false;
    options.onSamples = [self](std::span<const std::int16_t> samples) {
        if (samples.empty()) {
            return;
        }
        QByteArray pcm(reinterpret_cast<const char *>(samples.data()),
                       static_cast<qsizetype>(samples.size_bytes()));
        QMetaObject::invokeMethod(
            self,
            [self, pcm = std::move(pcm)] {
                if (!self) {
                    return;
                }
                self->m_capturedAudio.append(pcm);
                self->queueRecognizerAudio(pcm, self->m_audioSampleRate,
                                           self->m_audioChannels);
            },
            Qt::QueuedConnection);
    };
    const auto result = capture->start(std::move(options));
    if (result) {
        m_audioCapture = std::move(capture);
        return {};
    }
    SPDLOG_ERROR("Failed to start microphone: {}", result.error());
    return std::unexpected(tr("Failed to start microphone"));
}

void VoicePipelineController::stopAudioCapture()
{
    if (m_audioCapture) {
        if (const auto stopped = m_audioCapture->stop(); !stopped) {
            SPDLOG_WARN("Failed to stop microphone: {}", stopped.error());
        }
        m_audioCapture.reset();
    }
}

bool VoicePipelineController::isAudioCaptureRunning() const
{
    return m_audioCapture != nullptr;
}

// ── Recognizer worker dispatch ───────────────────────────────────

void VoicePipelineController::queueRecognizerReset()
{
    if (!m_recognizer) {
        return;
    }

    auto *recognizer = m_recognizer;
    QMetaObject::invokeMethod(
        recognizer, [recognizer]() { recognizer->resetStream(); },
        Qt::QueuedConnection);
}

void VoicePipelineController::queueRecognizerAudio(const QByteArray &pcm16,
                                                   int sampleRate, int channels)
{
    if (!m_recognizer) {
        return;
    }

    auto *recognizer = m_recognizer;
    QMetaObject::invokeMethod(
        recognizer,
        [recognizer, pcm16, sampleRate, channels]() {
            recognizer->acceptPcm16(pcm16, sampleRate, channels);
        },
        Qt::QueuedConnection);
}

void VoicePipelineController::queueRecognizerFinish()
{
    if (!m_recognizer) {
        return;
    }

    auto *recognizer = m_recognizer;
    QMetaObject::invokeMethod(
        recognizer, [recognizer]() { recognizer->finish(); },
        Qt::QueuedConnection);
}

// ── SpeechRecognizer lifecycle ──────────────────────────────────

void VoicePipelineController::loadSpeechRecognitionModel(
    const AsrPreset &preset)
{
    unloadSpeechRecognitionModel();

    auto recognizer =
        SpeechRecognizer::createFromPreset(preset, nullptr, false);
    if (!recognizer) {
        STATUSBAR_ERROR("{}", tr("Speech recognition model load failed: %1")
                                  .arg(recognizer.error()));
        return;
    }

    m_recognizerThread = std::make_unique<QThread>();
    m_recognizer = recognizer->release();
    m_recognizer->moveToThread(m_recognizerThread.get());

    connect(m_recognizerThread.get(), &QThread::finished, m_recognizer,
            &QObject::deleteLater);

    connect(m_recognizer, &SpeechRecognizer::resultChanged, this,
            &VoicePipelineController::onResult);

    m_recognizerThread->start();

    std::expected<void, QString> startResult;
    const bool invoked = QMetaObject::invokeMethod(
        m_recognizer,
        [this, &startResult]() { startResult = m_recognizer->start(); },
        Qt::BlockingQueuedConnection);
    if (!invoked || !startResult) {
        const QString error =
            invoked ? startResult.error()
                    : QStringLiteral("Failed to start recognizer thread.");
        unloadSpeechRecognitionModel();
        STATUSBAR_ERROR(
            "{}", tr("Speech recognition model load failed: %1").arg(error));
        return;
    }

    appConfig().settings.asrProviderId = preset.id;
    m_loadedPresetId = preset.id;
    markConfigDirty();
}

void VoicePipelineController::reloadOcrRecognizer()
{
    const auto &presets = appConfig().ocrPresets;
    const auto it = presets.find(appConfig().settings.ocrProviderId);
    if (it == presets.end()) {
        SPDLOG_WARN("reloadOcrRecognizer: unknown OCR provider '{}'",
                    appConfig().settings.ocrProviderId);
        m_ocrRecognizer.reset();
        return;
    }

    auto ocr = OcrRecognizer::createFromPreset(it->second);
    if (!ocr) {
        SPDLOG_WARN("reloadOcrRecognizer: failed to create: {}", ocr.error());
        m_ocrRecognizer.reset();
        return;
    }

    m_ocrRecognizer = std::move(*ocr);
    SPDLOG_INFO("OCR provider reloaded: {}", it->second.name);
}

void VoicePipelineController::unloadSpeechRecognitionModel()
{
    cancelApiStream();
    stopAudioCapture();

    if (m_recognizer) {
        auto *recognizer = m_recognizer;
        QThread *thread = m_recognizerThread.get();
        if (thread && thread->isRunning()) {
            QMetaObject::invokeMethod(
                recognizer, [recognizer]() { recognizer->stop(); },
                Qt::BlockingQueuedConnection);
            thread->quit();
            thread->wait();
        }
        else {
            delete recognizer;
        }
        m_recognizer = nullptr;
    }

    if (m_recognizerThread) {
        if (m_recognizerThread->isRunning()) {
            m_recognizerThread->quit();
            m_recognizerThread->wait();
        }
        m_recognizerThread.reset();
    }
    m_loadedPresetId.clear();
}

std::expected<void, QString> VoicePipelineController::reserveApiRecording()
{
    if (m_stage != PipelineStage::Idle) {
        return std::unexpected(tr("ASR engine is busy."));
    }
    if (!m_recognizer) {
        return std::unexpected(tr("Speech recognition model not loaded yet."));
    }
    m_apiRecordingReserved = true;
    setStage(PipelineStage::ApiTranscribing);
    return {};
}

void VoicePipelineController::releaseApiRecording()
{
    if (m_apiRecordingReserved) {
        m_apiRecordingReserved = false;
        setStage(PipelineStage::Idle);
    }
}

void VoicePipelineController::startApiStream(StreamCallback callback)
{
    if (m_stage != PipelineStage::Idle) {
        callback(std::unexpected(tr("ASR engine is busy.")));
        return;
    }
    if (!m_recognizer || !m_recognizer->isStreaming()) {
        callback(
            std::unexpected(tr("Selected model does not support streaming.")));
        return;
    }
    m_apiStreamActive = true;
    ++m_apiStreamGeneration;
    m_apiStreamText.clear();
    setStage(PipelineStage::ApiTranscribing);
    queueRecognizerReset();
    callback(QString{});
}

void VoicePipelineController::acceptApiStream(const QByteArray &pcm16,
                                              StreamCallback callback)
{
    executeApiStreamOperation(pcm16, false, std::move(callback));
}

void VoicePipelineController::finishApiStream(StreamCallback callback)
{
    executeApiStreamOperation({}, true, std::move(callback));
}

void VoicePipelineController::cancelApiStream()
{
    if (!m_apiStreamActive) {
        return;
    }
    m_apiStreamActive = false;
    ++m_apiStreamGeneration;
    if (auto pending = std::exchange(m_apiStreamPending, {})) {
        (*pending)(std::unexpected(tr("Streaming session cancelled.")));
    }
    queueRecognizerReset();
    setStage(PipelineStage::Idle);
}

void VoicePipelineController::executeApiStreamOperation(const QByteArray &pcm16,
                                                        bool finish,
                                                        StreamCallback callback)
{
    if (!m_apiStreamActive || !m_recognizer) {
        callback(std::unexpected(tr("No active streaming session.")));
        return;
    }
    const auto generation = m_apiStreamGeneration;
    QPointer<SpeechRecognizer> recognizer(m_recognizer);
    QPointer<VoicePipelineController> controller(this);
    auto completion = std::make_shared<StreamCallback>(std::move(callback));
    m_apiStreamPending = completion;
    const bool queued = QMetaObject::invokeMethod(
        recognizer,
        [recognizer, controller, generation, pcm16, finish,
         completion]() mutable {
            QString text;
            const auto connection = QObject::connect(
                recognizer, &SpeechRecognizer::resultChanged, recognizer,
                [&text](const QString &value, bool) { text = value; },
                Qt::DirectConnection);
            if (finish) {
                recognizer->finish();
            }
            else {
                recognizer->acceptPcm16(pcm16, 16000, 1);
            }
            QObject::disconnect(connection);
            if (controller) {
                QMetaObject::invokeMethod(
                    controller,
                    [controller, generation, finish, text,
                     completion]() mutable {
                        if (!controller || !controller->m_apiStreamActive ||
                            controller->m_apiStreamGeneration != generation)
                        {
                            (*completion)(std::unexpected(QStringLiteral(
                                "Streaming session cancelled.")));
                            return;
                        }
                        if (controller->m_apiStreamPending == completion) {
                            controller->m_apiStreamPending.reset();
                        }
                        if (!text.isEmpty() || finish) {
                            controller->m_apiStreamText = text;
                        }
                        auto result = controller->m_apiStreamText;
                        if (finish) {
                            controller->m_apiStreamActive = false;
                            controller->setStage(PipelineStage::Idle);
                        }
                        (*completion)(result);
                    },
                    Qt::QueuedConnection);
            }
        },
        Qt::QueuedConnection);
    if (!queued) {
        cancelApiStream();
    }
}

void VoicePipelineController::submitApiTranscription(
    const QByteArray &pcm16, int sampleRate, int channels,
    std::function<void(const ApiTranscriptionResult &)> callback)
{
    const auto reject = [&callback](const QString &error) {
        ApiTranscriptionResult result;
        result.error = error;
        callback(result);
    };

    if (m_stage != PipelineStage::Idle) {
        reject(tr("ASR engine is busy."));
        return;
    }
    if (!m_recognizer) {
        reject(tr("Speech recognition model not loaded yet."));
        return;
    }

    setStage(PipelineStage::ApiTranscribing);

    // Guard against the model being unloaded while the request is queued.
    QPointer<SpeechRecognizer> recognizer(m_recognizer);
    const double duration = sampleRate > 0 && channels > 0
                                ? pcm16.size() / 2.0 / channels / sampleRate
                                : 0.0;

    QMetaObject::invokeMethod(
        recognizer,
        [this, recognizer, pcm16, sampleRate, channels, duration,
         callback = std::move(callback)]() mutable {
            if (!recognizer) {
                QMetaObject::invokeMethod(
                    this,
                    [this, callback = std::move(callback)]() mutable {
                        setStage(PipelineStage::Idle);
                        ApiTranscriptionResult result;
                        result.error =
                            tr("Speech recognition model was unloaded.");
                        callback(std::move(result));
                    },
                    Qt::QueuedConnection);
                return;
            }

            ApiTranscriptionResult result;
            result.duration = duration;

            // Captured synchronously on the recognizer thread: both
            // recognizer kinds emit their single final resultChanged from
            // finish(), which runs here.
            const auto connection = connect(
                recognizer, &SpeechRecognizer::resultChanged, recognizer,
                [&result](const QString &text, bool isFinal) {
                    if (isFinal) {
                        result.text = text;
                    }
                },
                Qt::DirectConnection);

            recognizer->resetStream();
            recognizer->acceptPcm16(pcm16, sampleRate, channels);
            recognizer->finish();
            disconnect(connection);

            QMetaObject::invokeMethod(
                this,
                [this, callback = std::move(callback),
                 result = std::move(result)]() mutable {
                    setStage(PipelineStage::Idle);
                    callback(std::move(result));
                },
                Qt::QueuedConnection);
        },
        Qt::QueuedConnection);
}

QCoro::Task<void> VoicePipelineController::executeApiOcr(
    QImage image, QPointer<OcrRecognizer> recognizer,
    std::function<void(const ApiOcrResult &)> callback)
{
    ApiOcrResult result;
    if (!recognizer) {
        result.error = tr("OCR provider was unloaded.");
    }
    else {
        result.text = co_await recognizer->recognizeText(image);
    }

    setStage(PipelineStage::Idle);
    callback(result);
}

QCoro::Task<void> VoicePipelineController::executeDetailedOcr(
    QImage image, QPointer<OcrRecognizer> recognizer,
    std::function<void(const ApiOcrResult &)> callback)
{
    ApiOcrResult result;
    if (!recognizer) {
        result.error = tr("OCR provider was unloaded.");
    }
    else {
        const OcrResult ocrResult =
            co_await recognizer->recognizeDetailed(image);
        result.text = ocrResult.text;
        result.blocks = ocrResult.blocks;
    }

    setStage(PipelineStage::Idle);
    callback(result);
}

void VoicePipelineController::submitApiOcr(
    const QImage &image, std::function<void(const ApiOcrResult &)> callback)
{
    const auto reject = [&callback](const QString &error) {
        ApiOcrResult result;
        result.error = error;
        callback(result);
    };

    if (m_stage != PipelineStage::Idle) {
        reject(tr("OCR engine is busy."));
        return;
    }
    if (!m_ocrRecognizer || !m_ocrRecognizer->isAvailable()) {
        reject(tr("OCR provider is not available."));
        return;
    }
    if (image.isNull()) {
        reject(tr("The image is empty."));
        return;
    }

    setStage(PipelineStage::ApiTranscribing);
    executeApiOcr(image.copy(), QPointer<OcrRecognizer>(m_ocrRecognizer.get()),
                  std::move(callback));
}

void VoicePipelineController::submitDetailedOcr(
    const QImage &image, std::function<void(const ApiOcrResult &)> callback)
{
    const auto reject = [&callback](const QString &error) {
        ApiOcrResult result;
        result.error = error;
        callback(result);
    };

    if (m_stage != PipelineStage::Idle) {
        reject(tr("OCR engine is busy."));
        return;
    }
    if (!m_ocrRecognizer || !m_ocrRecognizer->isAvailable()) {
        reject(tr("OCR provider is not available."));
        return;
    }
    if (image.isNull()) {
        reject(tr("The image is empty."));
        return;
    }

    setStage(PipelineStage::ApiTranscribing);
    executeDetailedOcr(image.copy(),
                       QPointer<OcrRecognizer>(m_ocrRecognizer.get()),
                       std::move(callback));
}

bool VoicePipelineController::isSpeechRecognitionModelLoaded() const
{
    return m_recognizer != nullptr;
}

SpeechRecognizer *VoicePipelineController::speechRecognizer() const
{
    return m_recognizer;
}

std::string VoicePipelineController::loadedPresetId() const
{
    return m_loadedPresetId;
}

} // namespace zenny
