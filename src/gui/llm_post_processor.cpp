#include "llm_post_processor.h"
#include "../core/llm_service.h"
#include "logging.h"
#include "app_config.h"
#include "clean_text.h"

#include <QByteArray>
#include <QCoro/QCoroFuture>
#include <QtConcurrent/QtConcurrentRun>

namespace zenny
{

namespace
{
void logLlmCost(const core::LlmUsage &usage, const LlmPreset &provider,
                const QString &model)
{
    const auto it = provider.models.find(model.toStdString());
    if (it == provider.models.end()) {
        return;
    }
    const auto &price = it->second.price;
    if (price.inputPer1M <= 0) {
        return;
    }
    const double promptCacheHit = usage.cacheHitTokens;
    const double promptCacheMiss = usage.cacheMissTokens;
    const double outputTokens = usage.completionTokens;
    const double totalTokens = usage.totalTokens;

    const double inputCost = promptCacheHit * price.cacheHitInputPer1M / 1e6 +
                             promptCacheMiss * price.cacheMissInputPer1M / 1e6;
    const double outputCost = outputTokens * price.outputPer1M / 1e6;
    const double totalCost = inputCost + outputCost;

    SPDLOG_INFO("LLM cost: {} tokens, ¥"
                "{:.6f} (cache hit: "
                "{:.0f} * ¥{:.4f}/M, cache "
                "miss: {:.0f} * ¥{:.4f}/M, "
                "output: {:.0f} * "
                "¥{:.4f}/M)",
                totalTokens, totalCost, promptCacheHit,
                price.cacheHitInputPer1M, promptCacheMiss,
                price.cacheMissInputPer1M, outputTokens, price.outputPer1M);
}

} // namespace

LlmPostProcessor::LlmPostProcessor(QObject *parent) : QObject(parent)
{
}

LlmPostProcessor::~LlmPostProcessor() = default;

QCoro::Task<QString> LlmPostProcessor::postProcess(const QString &text,
                                                   const QString &contextText,
                                                   const QString &hotwords)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        co_return text;
    }

    auto promise = std::make_unique<QPromise<QString>>();
    promise->start();
    QFuture<QString> future = promise->future();

    m_pending.emplace_back(PendingRequest{trimmed, contextText.trimmed(),
                                          hotwords.trimmed(),
                                          std::move(promise)});
    drainQueue();

    co_return co_await future;
}

void LlmPostProcessor::drainQueue()
{
    while (!m_pending.empty()) {
        sendCompletion(std::move(m_pending.front()));
        m_pending.pop_front();
    }
}

QCoro::Task<void> LlmPostProcessor::sendCompletion(PendingRequest request)
{
    QStringList lines = request.text.split('\n', Qt::SkipEmptyParts);
    const QString formattedInput = lines.join(", ");
    // OCR context filtering: optionally drop Chinese words and keep only
    // English words with 3+ letters instead of the default noise filtering.
    const QString cleanedContext =
        appConfig().settings.ocrEnglishWordsOnly
            ? extractEnglishWords(request.contextText)
            : extractOcrWords(request.contextText);

    const auto provider =
        appConfig().llmPresets.at(appConfig().settings.llmProviderId);
    const QString model = QString::fromStdString(provider.currentModel);
    core::LlmConfig config{provider.endpoint,
                           provider.currentModel,
                           provider.apiKey,
                           appConfig().settings.llmSystemPrompt,
                           appConfig().settings.llmUserPrompt,
                           provider.managedLocalService};
    const auto response = co_await QtConcurrent::run(
        [config = std::move(config),
         input = formattedInput.toUtf8().toStdString(),
         context = cleanedContext.toUtf8().toStdString(),
         hotwords = request.hotwords.toUtf8().toStdString()] {
            core::CprHttpClient client;
            return core::polishText(client, config, input, context, hotwords);
        });

    QString result = request.text;
    const bool requestFailed = !response;
    if (response) {
        result = QString::fromUtf8(response->text);
        if (response->usage) {
            logLlmCost(*response->usage, provider, model);
        }
    }
    else {
        SPDLOG_WARN("LLM post-process failed: {}", response.error());
    }

    if (request.promise && !request.promise->isCanceled()) {
        request.promise->addResult(result);
        request.promise->finish();
    }
    STATUSBAR_INFO("{}", requestFailed ? tr("LLM post-processing failed; "
                                            "using original text.")
                                       : tr("LLM post-processing complete."));
}

void LlmPostProcessor::failPending(const QString &reason)
{
    SPDLOG_WARN("LLM post-processor fallback: {}", reason);
    STATUSBAR_INFO("{}", reason);
    while (!m_pending.empty()) {
        auto &request = m_pending.front();
        if (request.promise && !request.promise->isCanceled()) {
            request.promise->addResult(request.text);
            request.promise->finish();
        }
        m_pending.pop_front();
    }
}

} // namespace zenny
