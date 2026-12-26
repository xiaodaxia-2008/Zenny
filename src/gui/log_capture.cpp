#include "log_capture.h"

#include <Raven.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/spdlog.h>

#include <iostream>
#include <utility>

namespace zenny::gui
{
namespace
{
constexpr size_t kMaxBufferedLines = 1000;
constexpr std::size_t kMaxLogBytes = 5ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaxLogFiles = 3;

std::string pathToUtf8(const std::filesystem::path &path)
{
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
}

class GuiLogSink final : public spdlog::sinks::base_sink<std::mutex>
{
public:
    explicit GuiLogSink(std::function<void(const std::string &)> onLine)
        : m_onLine(std::move(onLine))
    {
    }

protected:
    void sink_it_(const spdlog::details::log_msg &msg) override
    {
        spdlog::memory_buf_t formatted;
        formatter_->format(msg, formatted);
        std::string line(formatted.data(), formatted.size());
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
            line.pop_back();
        }
        if (m_onLine && !line.empty()) {
            m_onLine(line);
        }
    }

    void flush_() override
    {
    }

private:
    std::function<void(const std::string &)> m_onLine;
};
} // namespace

class LogCapture::TeeBuf final : public std::streambuf
{
public:
    TeeBuf(std::streambuf *original, bool isError)
        : m_original(original), m_isError(isError)
    {
    }

protected:
    int overflow(int ch) override
    {
        if (ch == traits_type::eof()) {
            return traits_type::not_eof(ch);
        }
        const char c = static_cast<char>(ch);
        if (m_original) {
            m_original->sputc(c);
        }
        if (c == '\r') {
            return ch;
        }
        if (c == '\n') {
            flushLine();
        }
        else {
            m_currentLine.push_back(c);
        }
        return ch;
    }

    int sync() override
    {
        if (m_original) {
            m_original->pubsync();
        }
        if (!m_currentLine.empty()) {
            flushLine();
        }
        return 0;
    }

private:
    void flushLine()
    {
        std::string line = std::exchange(m_currentLine, {});
        if (m_isError) {
            spdlog::error("{}", line);
        }
        else {
            spdlog::info("{}", line);
        }
    }

    std::streambuf *m_original = nullptr;
    bool m_isError = false;
    std::string m_currentLine;
};

LogCapture::LogCapture(std::filesystem::path logPath)
    : m_logPath(std::move(logPath))
{
    std::error_code ec;
    std::filesystem::create_directories(m_logPath.parent_path(), ec);

    std::vector<spdlog::sink_ptr> sinks;
    try {
        sinks.push_back(std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
            pathToUtf8(m_logPath), kMaxLogBytes, kMaxLogFiles));
    }
    catch (...) {
    }
    sinks.push_back(std::make_shared<GuiLogSink>(
        [this](const std::string &line) { appendLine(line); }));

    m_previousLogger = spdlog::default_logger();
    m_logger =
        std::make_shared<spdlog::logger>("zenvox", sinks.begin(), sinks.end());
    m_logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");
    m_logger->set_level(spdlog::level::info);
    m_logger->flush_on(spdlog::level::info);
    spdlog::set_default_logger(m_logger);

    m_origCout = std::cout.rdbuf();
    m_origCerr = std::cerr.rdbuf();
    m_coutTee = std::make_unique<TeeBuf>(m_origCout, false);
    m_cerrTee = std::make_unique<TeeBuf>(m_origCerr, true);
    std::cout.rdbuf(m_coutTee.get());
    std::cerr.rdbuf(m_cerrTee.get());
}

LogCapture::~LogCapture()
{
    if (m_origCout) {
        std::cout.flush();
        std::cout.rdbuf(m_origCout);
    }
    if (m_origCerr) {
        std::cerr.flush();
        std::cerr.rdbuf(m_origCerr);
    }
    if (m_logger) {
        m_logger->flush();
    }
    if (m_previousLogger) {
        spdlog::set_default_logger(m_previousLogger);
    }
}

void LogCapture::appendLine(const std::string &line)
{
    {
        std::lock_guard lock(m_mutex);
        m_lines.push_back(line);
        while (m_lines.size() > kMaxBufferedLines) {
            m_lines.pop_front();
        }
    }
    m_dirty.store(true);
    Rwake_up();
}

bool LogCapture::consumeDirty()
{
    return m_dirty.exchange(false);
}

std::string LogCapture::snapshotText() const
{
    std::lock_guard lock(m_mutex);
    std::string result;
    for (size_t i = 0; i < m_lines.size(); ++i) {
        if (i > 0) {
            result.push_back('\n');
        }
        result.append(m_lines[i]);
    }
    return result;
}

void LogCapture::clearBuffer()
{
    std::lock_guard lock(m_mutex);
    m_lines.clear();
    m_dirty.store(true);
}
} // namespace zenny::gui
