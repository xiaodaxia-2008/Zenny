#include "../shell_tool.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace zenny::core
{
namespace
{
constexpr std::size_t kMaxCapturedBytes = 4 * 1024 * 1024;

std::string readPipe(int fd, bool &truncated)
{
    std::string output;
    std::array<char, 4096> buffer{};
    for (;;) {
        const ssize_t count = ::read(fd, buffer.data(), buffer.size());
        if (count > 0) {
            if (output.size() >= kMaxCapturedBytes) {
                truncated = true;
                continue;
            }
            const std::size_t room = kMaxCapturedBytes - output.size();
            if (static_cast<std::size_t>(count) > room) {
                output.append(buffer.data(), room);
                truncated = true;
            }
            else {
                output.append(buffer.data(), static_cast<std::size_t>(count));
            }
            continue;
        }
        if (count < 0 && errno == EINTR) {
            continue;
        }
        break;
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
    std::string normalized;
    normalized.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\r' && i + 1 < raw.size() && raw[i + 1] == '\n') {
            continue;
        }
        normalized.push_back(raw[i]);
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

    int stdoutPipe[2] = {-1, -1};
    int stderrPipe[2] = {-1, -1};
    if (::pipe(stdoutPipe) != 0 || ::pipe(stderrPipe) != 0) {
        result.error =
            std::string("failed to create output pipes: ") + std::strerror(errno);
        if (stdoutPipe[0] >= 0) {
            ::close(stdoutPipe[0]);
        }
        if (stdoutPipe[1] >= 0) {
            ::close(stdoutPipe[1]);
        }
        if (stderrPipe[0] >= 0) {
            ::close(stderrPipe[0]);
        }
        if (stderrPipe[1] >= 0) {
            ::close(stderrPipe[1]);
        }
        return result;
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        result.error = std::string("failed to fork shell: ") +
                        std::strerror(errno);
        ::close(stdoutPipe[0]);
        ::close(stdoutPipe[1]);
        ::close(stderrPipe[0]);
        ::close(stderrPipe[1]);
        return result;
    }

    if (pid == 0) {
        ::setpgid(0, 0);
        ::close(stdoutPipe[0]);
        ::close(stderrPipe[0]);
        ::dup2(stdoutPipe[1], STDOUT_FILENO);
        ::dup2(stderrPipe[1], STDERR_FILENO);
        ::close(stdoutPipe[1]);
        ::close(stderrPipe[1]);
        const int devNull = ::open("/dev/null", O_RDONLY);
        if (devNull >= 0) {
            ::dup2(devNull, STDIN_FILENO);
            if (devNull > STDERR_FILENO) {
                ::close(devNull);
            }
        }
        if (!options.workingDirectory.empty() &&
            ::chdir(options.workingDirectory.c_str()) != 0)
        {
            ::_exit(127);
        }
        ::execl("/bin/sh", "sh", "-c", command.c_str(),
                 static_cast<char *>(nullptr));
        ::_exit(127);
    }

    ::setpgid(pid, pid);
    ::close(stdoutPipe[1]);
    ::close(stderrPipe[1]);

    bool stdoutTruncated = false;
    bool stderrTruncated = false;
    std::string rawStdout;
    std::string rawStderr;
    std::thread stdoutReader([&] {
        rawStdout = readPipe(stdoutPipe[0], stdoutTruncated);
        ::close(stdoutPipe[0]);
    });
    std::thread stderrReader([&] {
        rawStderr = readPipe(stderrPipe[0], stderrTruncated);
        ::close(stderrPipe[0]);
    });

    int status = 0;
    bool exited = false;
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(std::max(1, options.timeoutMs));
    for (;;) {
        const pid_t waited = ::waitpid(pid, &status, WNOHANG);
        if (waited == pid || waited < 0) {
            exited = true;
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (!exited) {
        result.timedOut = true;
        ::kill(-pid, SIGKILL);
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
    }

    stdoutReader.join();
    stderrReader.join();

    result.launched = true;
    if (WIFEXITED(status)) {
        result.exitCode = WEXITSTATUS(status);
    }
    else if (WIFSIGNALED(status)) {
        result.exitCode = 128 + WTERMSIG(status);
    }
    else {
        result.exitCode = -1;
    }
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
