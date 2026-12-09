#pragma once

#include "../core/http_client.h"

#include <QFutureWatcher>
#include <QWidget>
#include <nlohmann/json_fwd.hpp>

class QLineEdit;
class QTextEdit;

namespace zenny
{

class AiChatWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit AiChatWidget(QWidget *parent = nullptr);

signals:
    void configurationChanged();

private:
    void submitMessage();
    void appendResult(const QString &title, const nlohmann::json &value);

    QTextEdit *m_transcript = nullptr;
    QLineEdit *m_input = nullptr;
    QFutureWatcher<core::HttpResponse> *m_requestWatcher = nullptr;
};

} // namespace zenny
