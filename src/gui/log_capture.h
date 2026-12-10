#pragma once

#include <atomic>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <streambuf>
#include <string>

namespace zenny::gui
{
class LogCapture final
{
public:
    explicit LogCapture(std::filesystem::path logPath);
    ~LogCapture();

    LogCapture(const LogCapture &) = delete;
    LogCapture &operator=(const LogCapture &) = delete;

    const std::filesystem::path &logPath() const
    {
        return m_logPath;
    }

    bool consumeDirty();
    std::string snapshotText() const;
    void clearBuffer();

private:
    class TeeBuf;

    void appendLine(const std::string &line);

    std::filesystem::path m_logPath;
    std::ofstream m_file;
    mutable std::mutex m_mutex;
    std::deque<std::string> m_lines;
    std::atomic_bool m_dirty{false};

    std::streambuf *m_origCout = nullptr;
    std::streambuf *m_origCerr = nullptr;
    std::unique_ptr<TeeBuf> m_coutTee;
    std::unique_ptr<TeeBuf> m_cerrTee;
};
} // namespace zenny::gui
