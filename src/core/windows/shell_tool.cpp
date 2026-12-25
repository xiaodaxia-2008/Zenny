#include "../shell_tool.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace zenny::core
{
namespace
{
constexpr std::size_t kMaxCapturedBytes = 4 * 1024 * 1024;

std::wstring widenUtf8(const std::string &text)
{
    if (text.empty()) {
        return {};
    }
    const int size =
        MultiByteToWideChar(CP_UTF8, 0, text.data(),
                             static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(),
                         static_cast<int>(text.size()), result.data(), size);
    return result;
}

std::string base64Bytes(const std::string &bytes)
{
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    std::size_t i = 0;
    while (i + 2 < bytes.size()) {
        const std::uint32_t value =
            (static_cast<std::uint8_t>(bytes[i]) << 16) |
            (static_cast<std::uint8_t>(bytes[i + 1]) << 8) |
            static_cast<std::uint8_t>(bytes[i + 2]);
        out.push_back(kTable[(value >> 18) & 0x3F]);
        out.push_back(kTable[(value >> 12) & 0x3F]);
        out.push_back(kTable[(value >> 6) & 0x3F]);
        out.push_back(kTable[value & 0x3F]);
        i += 3;
    }
    if (i < bytes.size()) {
        std::uint32_t value =
            static_cast<std::uint8_t>(bytes[i]) << 16;
        if (i + 1 < bytes.size()) {
            value |= static_cast<std::uint8_t>(bytes[i + 1]) << 8;
            out.push_back(kTable[(value >> 18) & 0x3F]);
            out.push_back(kTable[(value >> 12) & 0x3F]);
            out.push_back(kTable[(value >> 6) & 0x3F]);
            out.push_back('=');
        }
        else {
            out.push_back(kTable[(value >> 18) & 0x3F]);
            out.push_back(kTable[(value >> 12) & 0x3F]);
            out.push_back('=');
            out.push_back('=');
        }
    }
    return out;
}

std::string base64Utf16(const std::wstring &text)
{
    std::string bytes;
    bytes.reserve(text.size() * 2);
    for (const wchar_t c : text) {
        const auto value = static_cast<std::uint16_t>(c);
        bytes.push_back(static_cast<char>(value & 0xFF));
        bytes.push_back(static_cast<char>((value >> 8) & 0xFF));
    }
    return base64Bytes(bytes);
}

std::wstring findExecutable(const wchar_t *name)
{
    std::wstring buffer(MAX_PATH, L'\0');
    const DWORD length =
        SearchPathW(nullptr, name, nullptr, MAX_PATH, buffer.data(), nullptr);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    buffer.resize(length);
    return buffer;
}

std::wstring system32Directory()
{
    std::wstring buffer(MAX_PATH, L'\0');
    const DWORD length =
        GetEnvironmentVariableW(L"SystemRoot", buffer.data(), MAX_PATH);
    const std::wstring root =
        (length > 0 && length < MAX_PATH) ? std::wstring(buffer.data(), length)
                                           : std::wstring(L"C:\\Windows");
    return root + L"\\System32";
}

struct ShellChoice
{
    std::wstring application;
    std::wstring commandLine;
};

ShellChoice chooseShell(const std::string &command)
{
    ShellChoice choice;
    auto powershell = findExecutable(L"pwsh.exe");
    if (powershell.empty()) {
        std::wstring buffer(MAX_PATH, L'\0');
        const DWORD length = GetEnvironmentVariableW(
            L"ProgramFiles", buffer.data(), MAX_PATH);
        if (length > 0 && length < MAX_PATH) {
            const std::wstring candidate =
                std::wstring(buffer.data(), length) +
                L"\\PowerShell\\7\\pwsh.exe";
            if (GetFileAttributesW(candidate.c_str()) !=
                INVALID_FILE_ATTRIBUTES)
            {
                powershell = candidate;
            }
        }
    }
    if (powershell.empty()) {
        const std::wstring candidate =
            system32Directory() +
            L"\\WindowsPowerShell\\v1.0\\powershell.exe";
        if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
            powershell = candidate;
        }
    }
    if (!powershell.empty()) {
        const std::wstring script =
            L"[Console]::OutputEncoding = [System.Text.Encoding]::UTF8\n"
            L"$OutputEncoding = [System.Text.Encoding]::UTF8\n" +
            widenUtf8(command) +
            L"\nif ($LASTEXITCODE -ne $null) { exit $LASTEXITCODE }\n";
        choice.application = powershell;
        choice.commandLine = L"\"" + powershell +
                              L"\" -NoLogo -NoProfile -NonInteractive "
                              L"-EncodedCommand " +
                              widenUtf8(base64Utf16(script));
        return choice;
    }

    const std::wstring cmd = system32Directory() + L"\\cmd.exe";
    const std::wstring wrapped = widenUtf8("chcp 65001>nul & " + command);
    choice.application = cmd;
    choice.commandLine =
        L"\"" + cmd + L"\" /d /s /c \"" + wrapped + L"\"";
    return choice;
}

std::string readPipe(HANDLE pipe, bool &truncated)
{
    std::string output;
    char buffer[4096];
    DWORD read = 0;
    while (ReadFile(pipe, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
        if (output.size() >= kMaxCapturedBytes) {
            truncated = true;
            continue;
        }
        const std::size_t room = kMaxCapturedBytes - output.size();
        if (read > room) {
            output.append(buffer, room);
            truncated = true;
        }
        else {
            output.append(buffer, read);
        }
    }
    return output;
}

std::string normalizeOutput(std::string raw, bool &truncated,
                             std::size_t maxBytes)
{
    if (raw.size() >= 3 &&
        static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF)
    {
        raw.erase(0, 3);
    }

    std::string utf8;
    if (raw.empty()) {
        utf8.clear();
    }
    else if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(),
                                  static_cast<int>(raw.size()), nullptr,
                                  0) > 0)
    {
        utf8 = std::move(raw);
    }
    else {
        const UINT codePage = GetOEMCP();
        const int wideLength = MultiByteToWideChar(
            codePage, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
        if (wideLength > 0) {
            std::wstring wide(static_cast<std::size_t>(wideLength), L'\0');
            MultiByteToWideChar(codePage, 0, raw.data(),
                                 static_cast<int>(raw.size()), wide.data(),
                                 wideLength);
            const int utf8Length = WideCharToMultiByte(
                CP_UTF8, 0, wide.data(), wideLength, nullptr, 0, nullptr,
                nullptr);
            if (utf8Length > 0) {
                utf8.resize(static_cast<std::size_t>(utf8Length));
                WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLength,
                                     utf8.data(), utf8Length, nullptr, nullptr);
            }
            else {
                utf8 = std::move(raw);
            }
        }
        else {
            utf8 = std::move(raw);
        }
    }

    std::string normalized;
    normalized.reserve(utf8.size());
    for (std::size_t i = 0; i < utf8.size(); ++i) {
        if (utf8[i] == '\r' && i + 1 < utf8.size() && utf8[i + 1] == '\n') {
            continue;
        }
        normalized.push_back(utf8[i]);
    }

    bool cut = false;
    auto limited = truncateShellOutput(std::move(normalized), maxBytes, cut);
    truncated = truncated || cut;
    return limited;
}
} // namespace

ShellCommandResult runShellCommand(const std::string &command,
                                    const ShellCommandOptions &options)
{
    ShellCommandResult result;
    if (command.empty()) {
        result.error = "command is empty";
        return result;
    }

    const auto shell = chooseShell(command);
    const std::u8string utf8Directory = options.workingDirectory.u8string();
    const std::wstring workingDirectory = widenUtf8(
        std::string(reinterpret_cast<const char *>(utf8Directory.data()),
                    utf8Directory.size()));

    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;
    HANDLE stdoutRead = nullptr;
    HANDLE stdoutWrite = nullptr;
    HANDLE stderrRead = nullptr;
    HANDLE stderrWrite = nullptr;
    if (!CreatePipe(&stdoutRead, &stdoutWrite, &attributes, 0) ||
        !CreatePipe(&stderrRead, &stderrWrite, &attributes, 0))
    {
        result.error = "failed to create output pipes";
        if (stdoutRead) {
            CloseHandle(stdoutRead);
        }
        if (stdoutWrite) {
            CloseHandle(stdoutWrite);
        }
        if (stderrRead) {
            CloseHandle(stderrRead);
        }
        if (stderrWrite) {
            CloseHandle(stderrWrite);
        }
        return result;
    }
    SetHandleInformation(stdoutRead, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stderrRead, HANDLE_FLAG_INHERIT, 0);

    HANDLE nulInput = CreateFileW(L"NUL", GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   &attributes, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = nulInput;
    startup.hStdOutput = stdoutWrite;
    startup.hStdError = stderrWrite;

    std::vector<wchar_t> commandLine(shell.commandLine.begin(),
                                      shell.commandLine.end());
    commandLine.push_back(L'\0');

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                  &limits, sizeof(limits));
    }

    PROCESS_INFORMATION process{};
    const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
    const BOOL created = CreateProcessW(
        shell.application.c_str(), commandLine.data(), nullptr, nullptr, TRUE,
        flags, nullptr,
        workingDirectory.empty() ? nullptr : workingDirectory.c_str(),
        &startup, &process);

    CloseHandle(stdoutWrite);
    CloseHandle(stderrWrite);
    if (nulInput) {
        CloseHandle(nulInput);
    }

    if (!created)
    {
        const DWORD code = GetLastError();
        CloseHandle(stdoutRead);
        CloseHandle(stderrRead);
        if (job) {
            CloseHandle(job);
        }
        result.error = "failed to start shell: " +
                        std::error_code(static_cast<int>(code),
                                         std::system_category())
                            .message();
        return result;
    }

    if (job) {
        // The process is now owned by the job so timeouts can terminate the
        // whole process tree.
        AssignProcessToJobObject(job, process.hProcess);
    }
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);

    bool stdoutTruncated = false;
    bool stderrTruncated = false;
    std::string rawStdout;
    std::string rawStderr;
    std::thread stdoutReader([&] {
        rawStdout = readPipe(stdoutRead, stdoutTruncated);
    });
    std::thread stderrReader([&] {
        rawStderr = readPipe(stderrRead, stderrTruncated);
    });

    const DWORD timeoutMs =
        static_cast<DWORD>(std::max(1, options.timeoutMs));
    const DWORD waited = WaitForSingleObject(process.hProcess, timeoutMs);
    result.timedOut = waited == WAIT_TIMEOUT;
    if (result.timedOut) {
        if (job) {
            TerminateJobObject(job, 1);
        }
        else {
            TerminateProcess(process.hProcess, 1);
        }
        WaitForSingleObject(process.hProcess, 2000);
    }

    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    if (job) {
        // Close descendants left behind so the output pipes reach EOF.
        TerminateJobObject(job, result.timedOut ? 1 : 0);
    }

    stdoutReader.join();
    stderrReader.join();

    CloseHandle(stdoutRead);
    CloseHandle(stderrRead);
    CloseHandle(process.hProcess);
    if (job) {
        CloseHandle(job);
    }

    result.launched = true;
    result.exitCode = static_cast<int>(exitCode);
    result.truncated = stdoutTruncated || stderrTruncated;
    result.stdoutText = normalizeOutput(std::move(rawStdout),
                                         result.truncated,
                                         options.maxOutputChars);
    result.stderrText = normalizeOutput(std::move(rawStderr),
                                         result.truncated,
                                         options.maxOutputChars);
    return result;
}
} // namespace zenny::core
