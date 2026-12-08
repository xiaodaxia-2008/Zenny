#include "ai_chat_widget.h"

#include "app_config.h"
#include "application_service.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QTextEdit>
#include <QVBoxLayout>

namespace zenny
{

AiChatWidget::AiChatWidget(QWidget *parent) : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    auto *title = new QLabel(tr("AI Assistant"), this);
    title->setStyleSheet(QStringLiteral("font-size: 18px; font-weight: 600;"));
    layout->addWidget(title);

    auto *hint = new QLabel(tr("Uses the configured LLM. Configuration changes "
                               "require confirmation."),
                            this);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    m_transcript = new QTextEdit(this);
    m_transcript->setReadOnly(true);
    layout->addWidget(m_transcript, 1);

    auto *row = new QHBoxLayout;
    m_input = new QLineEdit(this);
    m_input->setPlaceholderText(
        tr("Ask Zenny to inspect or change a setting..."));
    auto *send = new QPushButton(tr("Send"), this);
    row->addWidget(m_input, 1);
    row->addWidget(send);
    layout->addLayout(row);
    connect(m_input, &QLineEdit::returnPressed, this,
            &AiChatWidget::submitMessage);
    connect(send, &QPushButton::clicked, this, &AiChatWidget::submitMessage);

    m_network = new QNetworkAccessManager(this);
    m_transcript->append(tr("Configure an OpenAI-compatible LLM on the LLM "
                            "Configuration page before chatting."));
}

void AiChatWidget::appendResult(const QString &title,
                                const nlohmann::json &value)
{
    m_transcript->append(
        QStringLiteral("<b>%1</b><pre>%2</pre>")
            .arg(title.toHtmlEscaped(),
                 QString::fromStdString(value.dump(2)).toHtmlEscaped()));
}

void AiChatWidget::submitMessage()
{
    const QString request = m_input->text().trimmed();
    if (request.isEmpty()) {
        return;
    }
    m_input->clear();
    m_transcript->append(
        QStringLiteral("<b>%1</b>").arg(request.toHtmlEscaped()));

    const auto &config = appConfig();
    const auto provider = config.llmPresets.find(config.settings.llmProviderId);
    if (provider == config.llmPresets.end() ||
        provider->second.endpoint.empty() ||
        provider->second.currentModel.empty())
    {
        m_transcript->append(
            tr("Please configure an LLM endpoint and model first."));
        return;
    }
    auto &service = ApplicationService::instance();
    const nlohmann::json properties = {
        {"language", {{"type", "string"}, {"enum", {"system", "zh", "en"}}}},
        {"theme", {{"type", "string"}, {"enum", {"system", "light", "dark"}}}},
        {"activeMode",
         {{"type", "string"},
          {"enum", {"asr_only", "asr_llm", "asr_llm_ocr"}}}},
        {"triggerHotkey", {{"type", "string"}}},
        {"modeSwitchHotkey", {{"type", "string"}}},
        {"revisionHotkey", {{"type", "string"}}},
        {"useClipboard", {{"type", "boolean"}}},
        {"copyToClipboard", {{"type", "boolean"}}},
        {"restoreClipboard", {{"type", "boolean"}}},
        {"startMinimized", {{"type", "boolean"}}},
        {"pasteDelayMs",
         {{"type", "integer"}, {"minimum", 0}, {"maximum", 5000}}},
        {"overlayOpacity",
         {{"type", "number"}, {"minimum", 0.1}, {"maximum", 1.0}}},
    };
    const nlohmann::json tools = nlohmann::json::array(
        {{{"type", "function"},
          {"function",
           {{"name", "update_config"},
            {"description", "Update one or more Zenny settings. Only change "
                            "settings explicitly requested by the user."},
            {"parameters",
             {{"type", "object"},
              {"properties", properties},
              {"additionalProperties", false}}}}}}});
    const nlohmann::json payload = {
        {"model", provider->second.currentModel},
        {"stream", false},
        {"messages",
         {{{"role", "system"},
           {"content",
            "You are Zenny's settings assistant. Use the current state below "
            "to answer the user. Use the update_config tool for explicitly "
            "requested settings. Never claim changes were made unless a tool "
            "actually executes. State: " +
                service.getAppState().dump()}},
          {{"role", "user"}, {"content", request.toStdString()}}}},
        {"tools", tools},
    };
    QNetworkRequest networkRequest{
        QUrl(QString::fromStdString(provider->second.endpoint))};
    networkRequest.setHeader(QNetworkRequest::ContentTypeHeader,
                             "application/json");
    networkRequest.setTransferTimeout(60000);
    if (!provider->second.apiKey.empty()) {
        networkRequest.setRawHeader(
            "Authorization",
            QByteArray("Bearer ") +
                QByteArray::fromStdString(provider->second.apiKey));
    }
    m_input->setEnabled(false);
    auto *reply = m_network->post(networkRequest,
                                  QByteArray::fromStdString(payload.dump()));
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        m_input->setEnabled(true);
        if (reply->error() != QNetworkReply::NoError) {
            m_transcript->append(
                tr("LLM request failed: %1")
                    .arg(reply->errorString().toHtmlEscaped()));
            reply->deleteLater();
            return;
        }
        try {
            const auto doc =
                nlohmann::json::parse(reply->readAll().toStdString());
            const auto &message = doc.at("choices").at(0).at("message");
            if (message.contains("content") &&
                message.at("content").is_string())
            {
                m_transcript->append(
                    QString::fromStdString(
                        message.at("content").get<std::string>())
                        .toHtmlEscaped());
            }
            if (message.contains("tool_calls") &&
                message.at("tool_calls").is_array())
            {
                for (const auto &call : message.at("tool_calls")) {
                    const auto &function = call.at("function");
                    const auto name = function.at("name").get<std::string>();
                    const auto args = nlohmann::json::parse(
                        function.at("arguments").get<std::string>());
                    if (name != "update_config") {
                        m_transcript->append(tr("Unsupported tool requested."));
                        continue;
                    }
                    const auto answer = QMessageBox::question(
                        this, tr("Confirm settings change"),
                        tr("Allow the assistant to apply these settings?\n\n%1")
                            .arg(QString::fromStdString(args.dump(2))));
                    if (answer != QMessageBox::Yes) {
                        m_transcript->append(tr("Settings change canceled."));
                        continue;
                    }
                    const auto result =
                        ApplicationService::instance().executeTool(name, args);
                    m_transcript->append(
                        QString::fromStdString(result.message).toHtmlEscaped());
                    if (result.success) {
                        emit configurationChanged();
                        appendResult(tr("Application state"), result.data);
                    }
                }
            }
        }
        catch (const nlohmann::json::exception &e) {
            m_transcript->append(
                tr("Invalid LLM response: %1")
                    .arg(QString::fromUtf8(e.what()).toHtmlEscaped()));
        }
        reply->deleteLater();
    });
}

} // namespace zenny
