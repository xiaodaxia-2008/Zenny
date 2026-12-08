#pragma once

#include <QWidget>
#include <nlohmann/json_fwd.hpp>

class QLineEdit;
class QTextEdit;
class QNetworkAccessManager;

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
    QNetworkAccessManager *m_network = nullptr;
};

} // namespace zenny
