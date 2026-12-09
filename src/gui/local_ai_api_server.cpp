#include "local_ai_api_server.h"

#include "../core/application_api.h"
#include "../core/ffmpeg_decode.h"
#include "../core/http_request_parser.h"
#include "../core/multipart.h"
#include "app_config.h"
#include "audio_utils.h"
#include "logging.h"
#include "tts/edge_tts_engine.h"
#include "tts/melo_tts_engine.h"
#include "tts/tts_audio.h"
#include "tts_engine.h"
#include "voice_pipeline_controller.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QEventLoop>
#include <QHostAddress>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <vector>

namespace zenny
{

namespace
{

constexpr qint64 MaxRequestBodyBytes = 64LL * 1024 * 1024;
constexpr qint64 MaxHeaderBytes = 16 * 1024;
constexpr int ConnectionTimeoutMs = 30000;
constexpr int TranscriptionTimeoutMs = 300000;
constexpr int OcrTimeoutMs = 120000;
constexpr qint64 MaxOcrImagePixels = 100000000;

QString statusText(int code)
{
    switch (code) {
    case 200:
        return QStringLiteral("OK");
    case 204:
        return QStringLiteral("No Content");
    case 400:
        return QStringLiteral("Bad Request");
    case 401:
        return QStringLiteral("Unauthorized");
    case 404:
        return QStringLiteral("Not Found");
    case 405:
        return QStringLiteral("Method Not Allowed");
    case 413:
        return QStringLiteral("Payload Too Large");
    case 415:
        return QStringLiteral("Unsupported Media Type");
    case 500:
        return QStringLiteral("Internal Server Error");
    case 501:
        return QStringLiteral("Not Implemented");
    case 503:
        return QStringLiteral("Service Unavailable");
    default:
        return QStringLiteral("Unknown");
    }
}

QString jsonEscape(const QString &text)
{
    QString out;
    out.reserve(text.size() + 8);
    for (const QChar c : text) {
        switch (c.unicode()) {
        case u'"':
            out += QLatin1String("\\\"");
            break;
        case u'\\':
            out += QLatin1String("\\\\");
            break;
        case u'\n':
            out += QLatin1String("\\n");
            break;
        case u'\r':
            out += QLatin1String("\\r");
            break;
        case u'\t':
            out += QLatin1String("\\t");
            break;
        default:
            if (c.unicode() < 0x20) {
                out += QStringLiteral("\\u%1").arg(c.unicode(), 4, 16,
                                                   QLatin1Char('0'));
            }
            else {
                out += c;
            }
            break;
        }
    }
    return out;
}

QByteArray buildResponse(int code, const QByteArray &body,
                         const char *contentType)
{
    const QByteArray status = statusText(code).toLatin1();
    const QByteArray head =
        "HTTP/1.1 " + QByteArray::number(code) + " " + status +
        "\r\n"
        "Content-Type: " +
        contentType +
        "\r\n"
        "Content-Length: " +
        QByteArray::number(body.size()) +
        "\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        "Access-Control-Allow-Headers: Content-Type, Authorization, "
        "Content-Length\r\n"
        "Connection: close\r\n"
        "\r\n";
    return head + body;
}

struct MultipartField
{
    QString name;
    QString fileName;
    QString contentType;
    QByteArray data;
};

std::optional<std::vector<MultipartField>>
parseMultipart(const QByteArray &body, const QByteArray &boundary)
{
    const auto result = core::parseMultipart(
        {reinterpret_cast<const std::uint8_t *>(body.constData()),
         static_cast<std::size_t>(body.size())},
        std::string_view(boundary.constData(),
                         static_cast<std::size_t>(boundary.size())));
    if (!result) {
        return std::nullopt;
    }
    std::vector<MultipartField> fields;
    fields.reserve(result->size());
    for (const auto &field : *result) {
        fields.push_back(
            {QString::fromLatin1(field.name.data(), field.name.size()),
             QString::fromLatin1(field.fileName.data(), field.fileName.size()),
             QString::fromLatin1(field.contentType.data(),
                                 field.contentType.size()),
             QByteArray(reinterpret_cast<const char *>(field.data.data()),
                        static_cast<qsizetype>(field.data.size()))});
    }
    return fields;
}

std::optional<QImage> decodeOcrImage(const QByteArray &data)
{
    QBuffer buffer;
    buffer.setData(data);
    if (!buffer.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }

    QImageReader reader(&buffer);
    const QSize imageSize = reader.size();
    if (imageSize.isValid() &&
        (imageSize.width() <= 0 || imageSize.height() <= 0 ||
         static_cast<qint64>(imageSize.width()) * imageSize.height() >
             MaxOcrImagePixels))
    {
        return std::nullopt;
    }

    const QImage image = reader.read();
    if (image.isNull() ||
        static_cast<qint64>(image.width()) * image.height() > MaxOcrImagePixels)
    {
        return std::nullopt;
    }
    return image;
}

QString errorTypeForCode(int code)
{
    if (code == 401) {
        return QStringLiteral("authentication_error");
    }
    return QStringLiteral("invalid_request_error");
}

} // namespace

// ─────────────────────────────────────────────────────────────────────────
// LocalAiApiServer (main-thread facade)
// ─────────────────────────────────────────────────────────────────────────

namespace
{

static LocalAiApiServer *s_instance = nullptr;

} // namespace

class LocalAiApiServer::Core final : public QObject
{
    Q_OBJECT

public:
    struct ConnectionState
    {
        QTcpSocket *socket = nullptr;
        std::shared_ptr<core::HttpRequestParser> parser =
            std::make_shared<core::HttpRequestParser>(MaxHeaderBytes,
                                                      MaxRequestBodyBytes);
        QString method;
        QString path;
        QMap<QString, QString> headers;
        QByteArray body;
        bool continueSent = false;
        bool complete = false;
    };

    explicit Core(QObject *parent = nullptr) : QObject(parent)
    {
        m_server = new QTcpServer(this);
        connect(m_server, &QTcpServer::newConnection, this,
                &Core::onNewConnection);
    }

    void setTranscriber(ApiTranscriber transcriber)
    {
        m_transcriber = std::move(transcriber);
    }

signals:
    void listeningChanged(bool listening);
    void serverStarted(quint16 port);
    void errorOccurred(const QString &message);
    void transcriptionCompleted(const QString &text);

public slots:

    void applySettings()
    {
        const auto &settings = appConfig().settings;
        const bool enabled = settings.apiServerEnabled;
        const QString host =
            QString::fromStdString(settings.apiServerHost).trimmed();
        const quint16 port =
            static_cast<quint16>(std::clamp(settings.apiServerPort, 0, 65535));
        const QString apiKey = QString::fromStdString(settings.apiServerApiKey);

        const bool isListening = m_server->isListening();
        if (enabled == m_enabled && host == m_host && port == m_port &&
            apiKey == m_apiKey && isListening == enabled)
        {
            return;
        }

        m_enabled = enabled;
        m_host = host;
        m_port = port;
        m_apiKey = apiKey;

        if (isListening) {
            m_server->close();
            emit listeningChanged(false);
        }

        if (!enabled) {
            SPDLOG_INFO("API server: disabled");
            return;
        }

        QHostAddress address;
        if (host.isEmpty() || host == QStringLiteral("0.0.0.0")) {
            address = QHostAddress::AnyIPv4;
        }
        else if (host == QStringLiteral("::")) {
            address = QHostAddress::AnyIPv6;
        }
        else {
            address = QHostAddress(host);
            if (address.isNull()) {
                address = QHostAddress::LocalHost;
            }
        }

        if (!m_server->listen(address, port)) {
            SPDLOG_ERROR("API server: listen failed on {}:{} — {}", m_host,
                         port, m_server->errorString());
            emit errorOccurred(QStringLiteral("Failed to listen on %1:%2: %3")
                                   .arg(m_host)
                                   .arg(port)
                                   .arg(m_server->errorString()));
            emit listeningChanged(false);
            return;
        }

        emit serverStarted(m_server->serverPort());
        emit listeningChanged(true);
        SPDLOG_INFO("API server: listening on http://{}:{} "
                    "(OpenAI-compatible /v1/audio/transcriptions and /v1/ocr)",
                    m_host, m_server->serverPort());
    }

    void shutdown()
    {
        m_ttsEngine.reset();
        if (m_server->isListening()) {
            m_server->close();
        }
        for (QTcpSocket *socket : m_pending) {
            socket->abort();
        }
        m_pending.clear();
        for (QTcpSocket *socket : m_connections.keys()) {
            socket->abort();
        }
        m_connections.clear();
        m_active = nullptr;
        emit listeningChanged(false);
    }

private:
    void onNewConnection()
    {
        while (m_server->hasPendingConnections()) {
            auto *socket = m_server->nextPendingConnection();
            socket->setParent(this);
            ConnectionState state;
            state.socket = socket;
            m_connections.insert(socket, state);
            connect(socket, &QTcpSocket::readyRead, this, &Core::onReadyRead);
            connect(socket, &QTcpSocket::disconnected, this,
                    &Core::onDisconnected);
            auto *timer = new QTimer(socket);
            timer->setSingleShot(true);
            timer->setInterval(ConnectionTimeoutMs);
            connect(timer, &QTimer::timeout, socket, &QTcpSocket::abort);
            timer->start();
        }
    }

    void onReadyRead()
    {
        auto *socket = qobject_cast<QTcpSocket *>(sender());
        if (!socket) {
            return;
        }
        auto it = m_connections.find(socket);
        if (it == m_connections.end()) {
            return;
        }
        ConnectionState &state = it.value();

        const auto bytes = socket->readAll();
        const auto parsed = state.parser->append(
            {bytes.constData(), static_cast<std::size_t>(bytes.size())});
        if (!parsed) {
            const int status =
                parsed.error().find("limit") != std::string::npos ? 413 : 400;
            respondErrorAndClose(socket, status,
                                 QString::fromStdString(parsed.error()));
            return;
        }
        if (state.parser->headersReady() && !state.continueSent) {
            state.continueSent = true;
            const auto &request = state.parser->request();
            if (request[boost::beast::http::field::expect] == "100-continue") {
                socket->write("HTTP/1.1 100 Continue\r\n\r\n");
            }
        }
        if (!state.parser->complete()) {
            return;
        }
        const auto &request = state.parser->request();
        state.method = QString::fromLatin1(request.method_string().data(),
                                           request.method_string().size());
        state.path = QString::fromLatin1(request.target().data(),
                                         request.target().size());
        for (const auto &header : request) {
            const auto name = header.name_string();
            const auto value = header.value();
            state.headers.insert(
                QString::fromLatin1(name.data(), name.size()).toLower(),
                QString::fromLatin1(value.data(), value.size()));
        }
        state.body = QByteArray(request.body().data(),
                                static_cast<qsizetype>(request.body().size()));
        state.complete = true;

        if (auto *timer = socket->findChild<QTimer *>()) {
            timer->stop();
        }

        if (m_active) {
            m_pending.append(socket);
        }
        else {
            m_active = socket;
            processRequest(socket);
        }
    }

    void onDisconnected()
    {
        auto *socket = qobject_cast<QTcpSocket *>(sender());
        if (!socket) {
            return;
        }
        m_connections.remove(socket);
        m_pending.removeAll(socket);
        if (m_active == socket) {
            m_active = nullptr;
            socket->deleteLater();
            processNext();
        }
        else {
            socket->deleteLater();
        }
    }

    void processNext()
    {
        while (!m_active && !m_pending.isEmpty()) {
            QTcpSocket *socket = m_pending.takeFirst();
            auto it = m_connections.find(socket);
            if (it != m_connections.end() && it->complete) {
                m_active = socket;
                processRequest(socket);
                return;
            }
        }
    }

    void processRequest(QTcpSocket *socket)
    {
        auto it = m_connections.find(socket);
        if (it == m_connections.end()) {
            onDisconnectedFor(socket);
            return;
        }
        const ConnectionState &state = it.value();

        const QString method = state.method.toUpper();
        const QString path = state.path.section(QLatin1Char('?'), 0, 0);

        if (method == QStringLiteral("OPTIONS")) {
            respond(socket, 204, {}, "text/plain; charset=utf-8");
            return;
        }
        if (path == QStringLiteral("/") || path == QStringLiteral("/health") ||
            path == QStringLiteral("/healthz"))
        {
            handleHealth(socket);
            return;
        }
        if (path == QStringLiteral("/v1/models")) {
            if (method != QStringLiteral("GET")) {
                respondError(socket, 405, QStringLiteral("Method not allowed"));
                return;
            }
            if (!authorize(state)) {
                return;
            }
            handleModels(socket);
            return;
        }
        if (path == QStringLiteral("/v1/audio/transcriptions")) {
            if (method != QStringLiteral("POST")) {
                respondError(socket, 405, QStringLiteral("Method not allowed"));
                return;
            }
            if (!authorize(state)) {
                return;
            }
            handleTranscription(state);
            return;
        }
        if (path == QStringLiteral("/v1/ocr") ||
            path == QStringLiteral("/v1/images/ocr"))
        {
            if (method != QStringLiteral("POST")) {
                respondError(socket, 405, QStringLiteral("Method not allowed"));
                return;
            }
            if (!authorize(state)) {
                return;
            }
            handleOcr(state);
            return;
        }
        if (path == QStringLiteral("/v1/audio/speech")) {
            if (method != QStringLiteral("POST")) {
                respondError(socket, 405, QStringLiteral("Method not allowed"));
                return;
            }
            if (!authorize(state)) {
                return;
            }
            handleSpeech(state);
            return;
        }

        respondError(socket, 404, QStringLiteral("Not found: %1").arg(path));
    }

    void handleHealth(QTcpSocket *socket)
    {
        const QString model =
            QString::fromStdString(appConfig().settings.asrProviderId);
        const QByteArray body =
            QStringLiteral("{\"status\":\"ok\",\"service\":\"Zenny\","
                           "\"model\":\"%1\"}")
                .arg(jsonEscape(model))
                .toUtf8();
        respond(socket, 200, body, "application/json; charset=utf-8");
    }

    void handleModels(QTcpSocket *socket)
    {
        // Only the model currently loaded into the shared recognizer is
        // available; any other model id in a request is ignored.
        const std::string &loadedId = appConfig().settings.asrProviderId;
        const auto &presets = appConfig().asrPresets;
        const auto it = presets.find(loadedId);
        QString item;
        if (it != presets.end()) {
            item =
                QStringLiteral("{\"id\":\"%1\",\"object\":\"model\","
                               "\"owned_by\":\"zenny\",\"name\":\"%2\"}")
                    .arg(jsonEscape(QString::fromStdString(it->first)),
                         jsonEscape(QString::fromStdString(it->second.name)));
        }
        const QByteArray body =
            QStringLiteral("{\"object\":\"list\",\"data\":[%1]}")
                .arg(item)
                .toUtf8();
        respond(socket, 200, body, "application/json; charset=utf-8");
    }

    void handleTranscription(const ConnectionState &state)
    {
        const QString contentType =
            state.headers.value(QStringLiteral("content-type"));
        const auto boundary =
            core::multipartBoundary(contentType.toLatin1().toStdString());
        if (!boundary) {
            respondError(state.socket, 400,
                         QStringLiteral("Expected multipart/form-data"));
            return;
        }

        auto fields =
            parseMultipart(state.body, QByteArray::fromStdString(*boundary));
        if (!fields) {
            respondError(state.socket, 400,
                         QStringLiteral("Invalid multipart body"));
            return;
        }

        const MultipartField *file = nullptr;
        QString language;
        QString responseFormat = QStringLiteral("json");
        QString prompt;
        for (const auto &field : *fields) {
            if (field.name == QStringLiteral("file")) {
                file = &field;
            }
            else if (field.name == QStringLiteral("language")) {
                language = QString::fromUtf8(field.data).trimmed();
            }
            else if (field.name == QStringLiteral("response_format")) {
                responseFormat = QString::fromUtf8(field.data).trimmed();
            }
            else if (field.name == QStringLiteral("prompt")) {
                prompt = QString::fromUtf8(field.data).trimmed();
            }
        }
        if (!file) {
            respondError(state.socket, 400,
                         QStringLiteral("Missing 'file' field"));
            return;
        }
        if (file->data.isEmpty()) {
            respondError(state.socket, 400, QStringLiteral("Empty audio file"));
            return;
        }
        if (language.isEmpty()) {
            const auto &presets = appConfig().asrPresets;
            const auto it = presets.find(appConfig().settings.asrProviderId);
            if (it != presets.end()) {
                language = QString::fromStdString(it->second.languages);
            }
        }

        QString error;
        TranscriptionResult result;
        if (m_transcriber) {
            result = m_transcriber(file->data, file->fileName, &error);
        }
        else {
            result = transcribeFile(file->data, file->fileName, &error);
        }
        if (!error.isEmpty()) {
            respondError(state.socket, 500, error);
            return;
        }

        emit transcriptionCompleted(result.text);

        if (responseFormat == QStringLiteral("text")) {
            respond(state.socket, 200, result.text.toUtf8(),
                    "text/plain; charset=utf-8");
            return;
        }
        if (responseFormat == QStringLiteral("verbose_json")) {
            const QByteArray body =
                QStringLiteral(
                    "{\"task\":\"transcribe\",\"language\":\"%1\","
                    "\"duration\":%2,\"text\":\"%3\",\"segments\":[]}")
                    .arg(jsonEscape(result.language.isEmpty()
                                        ? language
                                        : result.language),
                         QString::number(result.duration, 'g', 6),
                         jsonEscape(result.text))
                    .toUtf8();
            respond(state.socket, 200, body, "application/json; charset=utf-8");
            return;
        }

        const QByteArray body = QStringLiteral("{\"text\":\"%1\"}")
                                    .arg(jsonEscape(result.text))
                                    .toUtf8();
        respond(state.socket, 200, body, "application/json; charset=utf-8");
    }

    void handleOcr(const ConnectionState &state)
    {
        const QString contentType =
            state.headers.value(QStringLiteral("content-type"));
        const auto boundary =
            core::multipartBoundary(contentType.toLatin1().toStdString());
        if (!boundary) {
            respondError(state.socket, 400,
                         QStringLiteral("Expected multipart/form-data"));
            return;
        }
        auto fields =
            parseMultipart(state.body, QByteArray::fromStdString(*boundary));
        if (!fields) {
            respondError(state.socket, 400,
                         QStringLiteral("Invalid multipart body"));
            return;
        }

        const MultipartField *file = nullptr;
        QString responseFormat = QStringLiteral("json");
        for (const auto &field : *fields) {
            if (field.name == QStringLiteral("file")) {
                file = &field;
            }
            else if (field.name == QStringLiteral("response_format")) {
                responseFormat =
                    QString::fromUtf8(field.data).trimmed().toLower();
            }
        }
        if (!file) {
            respondError(state.socket, 400,
                         QStringLiteral("Missing 'file' field"));
            return;
        }
        if (file->data.isEmpty()) {
            respondError(state.socket, 400, QStringLiteral("Empty image file"));
            return;
        }
        if (responseFormat != QStringLiteral("json") &&
            responseFormat != QStringLiteral("text") &&
            responseFormat != QStringLiteral("verbose_json"))
        {
            respondError(state.socket, 400,
                         QStringLiteral("Unsupported response_format '%1'.")
                             .arg(responseFormat));
            return;
        }

        const auto image = decodeOcrImage(file->data);
        if (!image) {
            respondError(state.socket, 400,
                         QStringLiteral("Invalid or oversized image file"));
            return;
        }

        QString error;
        const QString text = recognizeOcr(*image, &error);
        if (!error.isEmpty()) {
            respondError(state.socket, 500, error);
            return;
        }

        if (responseFormat == QStringLiteral("text")) {
            respond(state.socket, 200, text.toUtf8(),
                    "text/plain; charset=utf-8");
            return;
        }
        if (responseFormat == QStringLiteral("verbose_json")) {
            const QByteArray body =
                QStringLiteral("{\"text\":\"%1\",\"width\":%2,\"height\":%3}")
                    .arg(jsonEscape(text))
                    .arg(image->width())
                    .arg(image->height())
                    .toUtf8();
            respond(state.socket, 200, body, "application/json; charset=utf-8");
            return;
        }

        const QByteArray body =
            QStringLiteral("{\"text\":\"%1\"}").arg(jsonEscape(text)).toUtf8();
        respond(state.socket, 200, body, "application/json; charset=utf-8");
    }

    void handleSpeech(const ConnectionState &state)
    {
        if (!core::isJsonContentType(
                state.headers.value(QStringLiteral("content-type"))
                    .toStdString()))
        {
            respondError(state.socket, 415,
                         QStringLiteral("application/json is required"));
            return;
        }
        QJsonParseError parseError;
        const QJsonDocument doc =
            QJsonDocument::fromJson(state.body, &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
            respondError(state.socket, 400,
                         QStringLiteral("Invalid JSON request body"));
            return;
        }
        const QJsonObject obj = doc.object();

        const QString input =
            obj.value(QLatin1String("input")).toString().trimmed();
        if (input.isEmpty()) {
            respondError(state.socket, 400,
                         QStringLiteral("The 'input' field is required."));
            return;
        }
        const QString voice =
            obj.value(QLatin1String("voice")).toString().trimmed();
        const QString responseFormat =
            obj.value(QLatin1String("response_format")).toString().trimmed();
        double speed = 1.0;
        if (obj.contains(QLatin1String("speed"))) {
            speed = obj.value(QLatin1String("speed")).toDouble(1.0);
        }

        const QString provider =
            QString::fromStdString(appConfig().settings.ttsProvider);
        TtsEngine *engine = getTtsEngine(provider);
        if (!engine) {
            respondError(state.socket, 503,
                         QStringLiteral("TTS provider '%1' is unavailable. "
                                        "Check the TTS settings or install the "
                                        "offline model.")
                             .arg(provider));
            return;
        }

        const TtsSynthesisResult result =
            engine->synthesize(input, voice, speed);
        if (!result.ok()) {
            respondError(state.socket, 500, result.error);
            return;
        }

        const QByteArray format = responseFormat.toLower().toUtf8();
        if (format.isEmpty() || format == "pcm") {
            respond(state.socket, 200, result.pcm24k,
                    "audio/pcm; rate=24000; bits=16; channels=1");
            return;
        }
        if (format == "wav") {
            respond(state.socket, 200, pcm16ToWav(result.pcm24k, 24000),
                    "audio/wav");
            return;
        }
        if (format == "mp3") {
            QString mp3Error;
            const QByteArray mp3 = pcm16ToMp3(result.pcm24k, 24000, &mp3Error);
            if (mp3.isEmpty()) {
                respondError(
                    state.socket, 500,
                    QStringLiteral("MP3 encoding failed: %1").arg(mp3Error));
                return;
            }
            respond(state.socket, 200, mp3, "audio/mpeg");
            return;
        }
        respondError(state.socket, 400,
                     QStringLiteral("Unsupported response_format '%1'.")
                         .arg(responseFormat));
    }

    TtsEngine *getTtsEngine(const QString &provider)
    {
        if (m_ttsEngine && m_ttsProvider == provider) {
            return m_ttsEngine.get();
        }
        m_ttsEngine.reset();
        m_ttsProvider = provider;

        if (provider == QStringLiteral("melo")) {
            if (!MeloTtsEngine::isModelInstalled()) {
                SPDLOG_WARN("MeloTTS: model not installed");
                return nullptr;
            }
            m_ttsEngine = std::make_unique<MeloTtsEngine>();
        }
        else if (provider == QStringLiteral("edge")) {
            m_ttsEngine = std::make_unique<EdgeTtsEngine>();
        }
        else {
            SPDLOG_WARN("API server: unknown TTS provider '{}'",
                        provider.toStdString());
            return nullptr;
        }
        return m_ttsEngine.get();
    }

    bool authorize(const ConnectionState &state)
    {
        if (m_apiKey.isEmpty()) {
            return true;
        }
        const QString authorization =
            state.headers.value(QStringLiteral("authorization"));
        if (!core::authorizeBearer(authorization.toUtf8().toStdString(),
                                   m_apiKey.toUtf8().toStdString()))
        {
            respondError(state.socket, 401, QStringLiteral("Invalid API key"));
            return false;
        }
        return true;
    }

    TranscriptionResult transcribeShared(const QByteArray &pcm16,
                                         int sampleRate, int channels,
                                         QString *error)
    {
        auto *controller = VoicePipelineController::instance();
        if (!controller) {
            *error = QStringLiteral("Voice input controller unavailable.");
            return {};
        }

        struct RequestState
        {
            std::mutex mutex;
            std::condition_variable condition;
            bool complete = false;
            TranscriptionResult result;
            QString error;
        };

        const auto state = std::make_shared<RequestState>();
        const auto shutdownConnection =
            connect(qApp, &QCoreApplication::aboutToQuit, qApp, [state] {
                {
                    std::lock_guard lock(state->mutex);
                    if (state->complete) {
                        return;
                    }
                    state->error =
                        QStringLiteral("Application is shutting down.");
                    state->complete = true;
                }
                state->condition.notify_one();
            });
        const bool queued = QMetaObject::invokeMethod(
            controller,
            [controller, state, pcm16, sampleRate, channels]() {
                controller->submitApiTranscription(
                    pcm16, sampleRate, channels,
                    [state](const ApiTranscriptionResult &r) {
                        {
                            std::lock_guard lock(state->mutex);
                            if (state->complete) {
                                return;
                            }
                            state->result.text = r.text;
                            state->result.duration = r.duration;
                            state->error = r.error;
                            state->complete = true;
                        }
                        state->condition.notify_one();
                    });
            },
            Qt::QueuedConnection);
        if (!queued) {
            QObject::disconnect(shutdownConnection);
            *error = QStringLiteral("Cannot dispatch transcription.");
            return {};
        }
        std::unique_lock lock(state->mutex);
        const bool completed = state->condition.wait_for(
            lock, std::chrono::milliseconds(TranscriptionTimeoutMs),
            [&state] { return state->complete; });
        QObject::disconnect(shutdownConnection);
        if (!completed) {
            *error = QStringLiteral("Transcription request timed out.");
            return {};
        }
        if (!state->error.isEmpty()) {
            *error = state->error;
            return {};
        }
        return state->result;
    }

    TranscriptionResult transcribeFile(const QByteArray &audioData,
                                       const QString &, QString *error)
    {
        const auto decoded = core::decodeRecognitionAudio(
            {reinterpret_cast<const std::uint8_t *>(audioData.constData()),
             static_cast<std::size_t>(audioData.size())});
        if (!decoded) {
            *error = QStringLiteral("Failed to decode audio: %1")
                         .arg(QString::fromStdString(decoded.error()));
            return {};
        }

        const auto bytes = core::pcm16LittleEndian(decoded->samples);
        const QByteArray pcm16(reinterpret_cast<const char *>(bytes.data()),
                               static_cast<qsizetype>(bytes.size()));
        TranscriptionResult result = transcribeShared(
            pcm16, decoded->sampleRate, decoded->channels, error);
        if (!error->isEmpty()) {
            return {};
        }

        const auto &presets = appConfig().asrPresets;
        const auto it = presets.find(appConfig().settings.asrProviderId);
        if (it != presets.end()) {
            result.language = QString::fromStdString(it->second.languages);
        }
        return result;
    }

    QString recognizeOcr(const QImage &image, QString *error)
    {
        auto *controller = VoicePipelineController::instance();
        if (!controller) {
            *error = QStringLiteral("Voice input controller unavailable.");
            return {};
        }

        struct OcrRequestState
        {
            std::mutex mutex;
            std::condition_variable condition;
            bool complete = false;
            QString text;
            QString error;
        };

        const auto state = std::make_shared<OcrRequestState>();

        const QMetaObject::Connection shutdownConnection =
            connect(qApp, &QCoreApplication::aboutToQuit, qApp, [state]() {
                {
                    std::lock_guard lock(state->mutex);
                    if (state->complete) {
                        return;
                    }
                    state->error =
                        QStringLiteral("Application is shutting down.");
                    state->complete = true;
                }
                state->condition.notify_one();
            });

        QMetaObject::invokeMethod(
            controller,
            [controller, state, image]() {
                controller->submitApiOcr(
                    image, [state](const ApiOcrResult &ocrResult) {
                        {
                            std::lock_guard lock(state->mutex);
                            state->text = ocrResult.text;
                            state->error = ocrResult.error;
                            state->complete = true;
                        }
                        state->condition.notify_one();
                    });
            },
            Qt::QueuedConnection);

        std::unique_lock lock(state->mutex);
        const bool completed = state->condition.wait_for(
            lock, std::chrono::milliseconds(OcrTimeoutMs),
            [&state]() { return state->complete; });
        QObject::disconnect(shutdownConnection);
        if (!completed) {
            *error = QStringLiteral("OCR request timed out.");
            return {};
        }

        if (!state->error.isEmpty()) {
            *error = state->error;
            return {};
        }
        return state->text;
    }

    void respond(QTcpSocket *socket, int code, const QByteArray &body,
                 const char *contentType)
    {
        socket->write(buildResponse(code, body, contentType));
        socket->flush();
        socket->disconnectFromHost();
    }

    void respondError(QTcpSocket *socket, int code, const QString &message)
    {
        const QByteArray body =
            QStringLiteral("{\"error\":{\"message\":\"%1\",\"type\":\"%2\","
                           "\"param\":null,\"code\":null}}")
                .arg(jsonEscape(message), jsonEscape(errorTypeForCode(code)))
                .toUtf8();
        respond(socket, code, body, "application/json; charset=utf-8");
    }

    void respondErrorAndClose(QTcpSocket *socket, int code,
                              const QString &message)
    {
        respondError(socket, code, message);
        m_pending.removeAll(socket);
        m_connections.remove(socket);
        socket->deleteLater();
    }

    void onDisconnectedFor(QTcpSocket *socket)
    {
        m_connections.remove(socket);
        m_pending.removeAll(socket);
        if (m_active == socket) {
            m_active = nullptr;
            socket->deleteLater();
            processNext();
        }
        else {
            socket->deleteLater();
        }
    }

    QTcpServer *m_server = nullptr;
    QList<QTcpSocket *> m_pending;
    QTcpSocket *m_active = nullptr;
    QHash<QTcpSocket *, ConnectionState> m_connections;
    ApiTranscriber m_transcriber;
    QString m_ttsProvider;
    std::unique_ptr<TtsEngine> m_ttsEngine;
    bool m_enabled = false;
    QString m_host;
    quint16 m_port = 0;
    QString m_apiKey;
};

LocalAiApiServer::LocalAiApiServer(QObject *parent) : QObject(parent)
{
    s_instance = this;
    m_thread = std::make_unique<QThread>();
    m_thread->setObjectName(QStringLiteral("ZennyApiServer"));
    m_core = new Core();
    m_core->moveToThread(m_thread.get());
    connect(m_core, &Core::listeningChanged, this,
            &LocalAiApiServer::listeningChanged);
    connect(m_core, &Core::serverStarted, this,
            &LocalAiApiServer::serverStarted);
    connect(m_core, &Core::errorOccurred, this,
            &LocalAiApiServer::errorOccurred);
    connect(m_core, &Core::transcriptionCompleted, this,
            &LocalAiApiServer::transcriptionCompleted);
    connect(m_thread.get(), &QThread::finished, m_core, &QObject::deleteLater);
    m_thread->start();
}

LocalAiApiServer::~LocalAiApiServer()
{
    shutdown();
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

LocalAiApiServer *LocalAiApiServer::instance()
{
    return s_instance;
}

void LocalAiApiServer::setTranscriber(ApiTranscriber transcriber)
{
    m_transcriber = std::move(transcriber);
}

void LocalAiApiServer::applySettings()
{
    ApiTranscriber transcriber = m_transcriber;
    Core *core = m_core;
    QMetaObject::invokeMethod(
        core,
        [core, transcriber = std::move(transcriber)]() mutable {
            if (transcriber) {
                core->setTranscriber(std::move(transcriber));
            }
            core->applySettings();
        },
        Qt::QueuedConnection);
}

void LocalAiApiServer::shutdown()
{
    if (!m_thread || !m_core) {
        return;
    }
    if (m_thread->isRunning()) {
        QMetaObject::invokeMethod(m_core, &Core::shutdown,
                                  Qt::BlockingQueuedConnection);
        m_thread->quit();
        m_thread->wait(3000);
    }
    m_core = nullptr;
    m_thread.reset();
}

} // namespace zenny

#include "local_ai_api_server.moc"
