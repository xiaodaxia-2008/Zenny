#include "log_capture.h"

#include <Raven.h>

#include <chrono>
#include <format>
#include <iostream>
#include <utility>

namespace zenny::gui
{
namespace
{
constexpr size_t kMaxBufferedLines = 1000;
constexpr std::uintmax_t kMaxLogBytes = 5ULL * 1024ULL * 1024ULL;
} // namespace

class LogCapture::TeeBuf final : public std::streambuf
{
public:
    TeeBuf(std::streambuf *original, LogCapture &owner, const char *level)
        : m_original(original), m_owner(owner), m_level(level)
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
        const auto now = std::chrono::floor<std::chrono::milliseconds>(
            std::chrono::system_clock::now());
        std::string timestamp;
        try {
            const auto local =
                std::chrono::zoned_time{std::chrono::current_zone(), now};
            timestamp = std::format("{:%Y-%m-%d %H:%M:%S}", local);
        }
        catch (...) {
            timestamp = std::format("{:%Y-%m-%d %H:%M:%S}", now);
        }
        const auto formatted =
            std::format("[{}] [{}] {}", timestamp, m_level, m_currentLine);
        m_currentLine.clear();
        m_owner.appendLine(formatted);
    }

    std::streambuf *m_original = nullptr;
    LogCapture &m_owner;
    const char *m_level = "info";
    std::string m_currentLine;
};

LogCapture::LogCapture(std::filesystem::path logPath)
    : m_logPath(std::move(logPath))
{
    std::error_code ec;
    std::filesystem::create_directories(m_logPath.parent_path(), ec);
    if (std::filesystem::is_regular_file(m_logPath, ec) &&
        std::filesystem::file_size(m_logPath, ec) >= kMaxLogBytes)
    {
        auto backup = m_logPath;
        backup.replace_extension(".1.log");
        std::filesystem::remove(backup, ec);
        std::filesystem::rename(m_logPath, backup, ec);
    }
    m_file.open(m_logPath, std::ios::app);

    m_origCout = std::cout.rdbuf();
    m_origCerr = std::cerr.rdbuf();
    m_coutTee = std::make_unique<TeeBuf>(m_origCout, *this, "info");
    m_cerrTee = std::make_unique<TeeBuf>(m_origCerr, *this, "error");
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
}

void LogCapture::appendLine(const std::string &line)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_file.is_open()) {
            m_file << line << '\n';
            m_file.flush();
        }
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
