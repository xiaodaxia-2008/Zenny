#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

namespace zenny::core
{
struct ShellCommandOptions
{
    std::filesystem::path workingDirectory;
    int timeoutMs = 30000;
    std::size_t maxOutputChars = 32000;
};

struct ShellCommandResult
{
    bool launched = false;
    int exitCode = -1;
    std::string stdoutText;
    std::string stderrText;
    bool timedOut = false;
    bool truncated = false;
    std::string error;
};

// Runs a non-interactive shell command and captures stdout/stderr.
// On Windows the command runs in PowerShell (pwsh.exe when available, then
// Windows PowerShell, then cmd.exe); on POSIX systems it runs through /bin/sh.
ShellCommandResult runShellCommand(const std::string &command,
                                    const ShellCommandOptions &options);

// Truncates text to at most maxBytes bytes without splitting a UTF-8 code
// point. A maxBytes of 0 means no limit.
inline std::string truncateShellOutput(std::string text, std::size_t maxBytes,
                                        bool &truncated)
{
    truncated = false;
    if (maxBytes == 0 || text.size() <= maxBytes) {
        return text;
    }
    truncated = true;
    std::size_t cut = maxBytes;
    while (cut > 0 &&
           (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
    {
        --cut;
    }
    text.resize(cut);
    return text;
}
} // namespace zenny::core
