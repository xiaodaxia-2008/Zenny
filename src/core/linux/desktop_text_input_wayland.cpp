#include "desktop_text_input_backends.h"

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace zenny::core
{
namespace
{
using Result = std::expected<void, std::string>;
using namespace std::chrono_literals;

bool hasExecutable(std::string_view name)
{
    const char *path = std::getenv("PATH");
    const std::string_view search = path ? path : "/usr/bin:/bin";
    size_t start = 0;
    std::string candidate;
    while (start <= search.size()) {
        const size_t end = search.find(':', start);
        const std::string_view dir =
            search.substr(start, end == std::string_view::npos
                                     ? std::string_view::npos
                                     : end - start);
        candidate.assign(dir);
        candidate += '/';
        candidate.append(name);
        if (::access(candidate.c_str(), X_OK) == 0) {
            return true;
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return false;
}

struct ChildOutput
{
    int exitCode = -1;
    std::string captured;
    bool timedOut = false;
};

std::string readAll(int fd)
{
    std::string out;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        out.append(buf, static_cast<size_t>(n));
    }
    return out;
}

bool waitPidTimeout(pid_t pid, int timeoutMs, int &status)
{
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        pid_t done = ::waitpid(pid, &status, WNOHANG);
        if (done == pid) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    }
    ::kill(pid, SIGKILL);
    ::waitpid(pid, &status, 0);
    return false;
}

// Run argv[0] with stdinData fed to stdin. Captures stderr (or stdout when
// captureStdout is true). No shell is involved so arbitrary UTF-8 is safe.
ChildOutput runCommand(const std::vector<std::string> &args,
                       std::string_view stdinData, int timeoutMs,
                       bool captureStdout)
{
    ChildOutput result;
    int inPipe[2] = {-1, -1};
    int outPipe[2] = {-1, -1};
    if (::pipe(inPipe) != 0 || ::pipe(outPipe) != 0) {
        if (inPipe[0] != -1) {
            ::close(inPipe[0]);
            ::close(inPipe[1]);
        }
        return result;
    }
    // Make the read end non-blocking in the parent to avoid blocking on
    // empty stderr after the child exits.
    ::fcntl(outPipe[0], F_SETFL, O_NONBLOCK);
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(inPipe[0]);
        ::close(inPipe[1]);
        ::close(outPipe[0]);
        ::close(outPipe[1]);
        return result;
    }
    if (pid == 0) {
        ::dup2(inPipe[0], STDIN_FILENO);
        if (captureStdout) {
            ::dup2(outPipe[1], STDOUT_FILENO);
            int devNull = ::open("/dev/null", O_WRONLY);
            if (devNull >= 0) {
                ::dup2(devNull, STDERR_FILENO);
                ::close(devNull);
            }
        }
        else {
            int devNull = ::open("/dev/null", O_WRONLY);
            if (devNull >= 0) {
                ::dup2(devNull, STDOUT_FILENO);
                ::close(devNull);
            }
            ::dup2(outPipe[1], STDERR_FILENO);
        }
        ::close(inPipe[0]);
        ::close(inPipe[1]);
        ::close(outPipe[0]);
        ::close(outPipe[1]);
        std::vector<char *> argv;
        argv.reserve(args.size() + 1);
        for (const auto &arg : args) {
            argv.push_back(const_cast<char *>(arg.c_str()));
        }
        argv.push_back(nullptr);
        ::execvp(argv[0], argv.data());
        _exit(127);
    }
    ::close(inPipe[0]);
    ::close(outPipe[1]);
    size_t written = 0;
    while (written < stdinData.size()) {
        const ssize_t n = ::write(inPipe[1], stdinData.data() + written,
                                  stdinData.size() - written);
        if (n <= 0) {
            break;
        }
        written += static_cast<size_t>(n);
    }
    ::close(inPipe[1]);
    int status = 0;
    const bool done = waitPidTimeout(pid, timeoutMs, status);
    result.captured = readAll(outPipe[0]);
    ::close(outPipe[0]);
    result.timedOut = !done;
    if (done && WIFEXITED(status)) {
        result.exitCode = WEXITSTATUS(status);
    }
    return result;
}

bool socketError(const std::string &stderrText)
{
    return stderrText.find("socket") != std::string::npos ||
           stderrText.find("ydotoold") != std::string::npos ||
           stderrText.find("No such file") != std::string::npos;
}

void tryStartUserDaemon()
{
    if (!hasExecutable("systemctl")) {
        return;
    }
    // Best effort: enable the upstream ydotool user unit. Never fails the
    // paste; the following ydotool retry reports the real error.
    runCommand({"systemctl", "--user", "start", "ydotool"}, {}, 3000, false);
}

ChildOutput runYdotoolKey(const std::vector<std::string> &keyArgs)
{
    std::vector<std::string> args{"ydotool", "key"};
    args.insert(args.end(), keyArgs.begin(), keyArgs.end());
    auto out = runCommand(args, {}, 5000, false);
    if (out.exitCode != 0 && socketError(out.captured)) {
        tryStartUserDaemon();
        std::this_thread::sleep_for(1000ms);
        out = runCommand(args, {}, 5000, false);
    }
    return out;
}

std::optional<std::string> snapshotClipboard()
{
    if (!hasExecutable("wl-paste")) {
        return std::nullopt;
    }
    // --no-newline keeps the bytes exact for a later wl-copy restore.
    auto out = runCommand(
        {"wl-paste", "--type", "text/plain", "--no-newline"}, {}, 1500, true);
    if (out.timedOut || out.exitCode != 0) {
        return std::nullopt;
    }
    return out.captured;
}

Result copyViaWlCopy(std::string_view text)
{
    if (!hasExecutable("wl-copy")) {
        return std::unexpected(
            "wl-copy is not installed (sudo apt install wl-clipboard)");
    }
    auto out =
        runCommand({"wl-copy", "--type", "text/plain"}, text, 3000, false);
    if (out.timedOut) {
        return std::unexpected("wl-copy timed out");
    }
    if (out.exitCode != 0) {
        std::string message = "wl-copy failed";
        if (!out.captured.empty()) {
            message += ": " + out.captured;
        }
        return std::unexpected(std::move(message));
    }
    return {};
}

Result clearClipboard()
{
    if (!hasExecutable("wl-copy")) {
        return {};
    }
    auto out = runCommand({"wl-copy", "--clear"}, {}, 2000, false);
    if (out.timedOut || out.exitCode != 0) {
        return {};
    }
    return {};
}

Result sendCopyShortcutViaYdotool()
{
    if (!hasExecutable("ydotool")) {
        return std::unexpected(
            "ydotool is not installed (sudo apt install ydotool)");
    }
    // evdev: 29 = Left Ctrl, 46 = C.
    auto out = runYdotoolKey({"29:1", "46:1", "46:0", "29:0"});
    if (out.timedOut) {
        return std::unexpected("ydotool timed out sending Ctrl+C");
    }
    if (out.exitCode != 0) {
        std::string message = "ydotool failed to send Ctrl+C";
        if (!out.captured.empty()) {
            message += ": " + out.captured;
        }
        if (socketError(out.captured)) {
            message += " (is ydotoold running? systemctl --user start "
                       "ydotool; user must be in the 'input' group, then "
                       "re-login)";
        }
        return std::unexpected(std::move(message));
    }
    return {};
}

Result sendPasteShortcutViaYdotool()
{
    if (!hasExecutable("ydotool")) {
        return std::unexpected(
            "ydotool is not installed (sudo apt install ydotool)");
    }
    // evdev: 29 = Left Ctrl, 47 = V.
    auto out = runYdotoolKey({"29:1", "47:1", "47:0", "29:0"});
    if (out.timedOut) {
        return std::unexpected("ydotool timed out sending Ctrl+V");
    }
    if (out.exitCode != 0) {
        std::string message = "ydotool failed to send Ctrl+V";
        if (!out.captured.empty()) {
            message += ": " + out.captured;
        }
        if (socketError(out.captured)) {
            message += " (is ydotoold running? systemctl --user start "
                       "ydotool; user must be in the 'input' group, then "
                       "re-login)";
        }
        return std::unexpected(std::move(message));
    }
    return {};
}

Result sendBackspaces(size_t count)
{
    if (count == 0) {
        return {};
    }
    if (!hasExecutable("ydotool")) {
        return std::unexpected(
            "ydotool is not installed (sudo apt install ydotool)");
    }
    // evdev: 14 = BackSpace. One key press per character.
    std::vector<std::string> keys;
    keys.reserve(count * 2);
    for (size_t i = 0; i < count; ++i) {
        keys.emplace_back("14:1");
        keys.emplace_back("14:0");
    }
    auto out = runYdotoolKey(keys);
    if (out.timedOut) {
        return std::unexpected("ydotool timed out sending BackSpace");
    }
    if (out.exitCode != 0) {
        std::string message = "ydotool failed to send BackSpace";
        if (!out.captured.empty()) {
            message += ": " + out.captured;
        }
        return std::unexpected(std::move(message));
    }
    return {};
}

size_t utf8Length(std::string_view text)
{
    size_t count = 0;
    for (unsigned char c : text) {
        if ((c & 0xc0) != 0x80) {
            ++count;
        }
    }
    return count;
}

Result outputViaWlCopyYdotool(std::string_view text, TextOutputOptions options,
                              size_t erase)
{
    if (text.empty() && erase == 0 && !options.replaceSelection) {
        return {};
    }
    const bool restore =
        options.restoreClipboard && !options.copyToClipboard;
    std::optional<std::string> previous;
    if (restore && !text.empty()) {
        previous = snapshotClipboard();
    }
    if (!text.empty()) {
        if (auto copied = copyViaWlCopy(text); !copied) {
            return copied;
        }
        // Give the compositor a moment to take clipboard ownership.
        std::this_thread::sleep_for(60ms);
    }
    if (options.replaceSelection) {
        if (auto deleted = sendBackspaces(1); !deleted) {
            return std::unexpected("Cannot replace selected text: " +
                                   deleted.error());
        }
    }
    if (erase > 0) {
        if (auto deleted = sendBackspaces(erase); !deleted) {
            return deleted;
        }
    }
    if (!text.empty()) {
        if (auto pasted = sendPasteShortcutViaYdotool(); !pasted) {
            return pasted;
        }
        // Let the target app finish pasting before restoring the clipboard.
        std::this_thread::sleep_for(350ms);
        if (restore) {
            if (previous && !previous->empty()) {
                (void)copyViaWlCopy(*previous);
            }
            else {
                (void)clearClipboard();
            }
        }
    }
    return {};
}
} // namespace

Result outputTextWithWayland(std::string_view text, TextOutputOptions options)
{
    return outputViaWlCopyYdotool(text, options, 0);
}

std::optional<std::string> snapshotWaylandClipboardText()
{
    return snapshotClipboard();
}

std::expected<std::string, std::string> readWaylandClipboardText()
{
    if (!hasExecutable("wl-paste")) {
        return std::unexpected(
            "wl-paste is not installed (sudo apt install wl-clipboard)");
    }
    auto out =
        runCommand({"wl-paste", "--type", "text/plain", "--no-newline"}, {},
                   2000, true);
    if (out.timedOut) {
        return std::unexpected("wl-paste timed out");
    }
    if (out.exitCode != 0) {
        // An empty clipboard exits non-zero; that simply means nothing was
        // copied and the caller reports that no selection was captured.
        return std::string{};
    }
    return out.captured;
}

std::expected<void, std::string> sendCopyShortcutWithWayland()
{
    return sendCopyShortcutViaYdotool();
}

std::expected<void, std::string> sendPasteShortcutWithWayland()
{
    return sendPasteShortcutViaYdotool();
}

std::expected<void, std::string> clearWaylandClipboard()
{
    return clearClipboard();
}

Result copyTextWithWayland(std::string_view text)
{
    return copyViaWlCopy(text);
}

Result replaceStreamedTextWithWayland(std::string_view previous,
                                      std::string_view next,
                                      TextOutputOptions options)
{
    return outputViaWlCopyYdotool(next, options, utf8Length(previous));
}

Result sendEnterWithWayland()
{
    if (!hasExecutable("ydotool")) {
        return std::unexpected(
            "ydotool is not installed (sudo apt install ydotool)");
    }
    // evdev: 28 = Enter.
    auto out = runYdotoolKey({"28:1", "28:0"});
    if (out.timedOut) {
        return std::unexpected("ydotool timed out sending Enter");
    }
    if (out.exitCode != 0) {
        std::string message = "ydotool failed to send Enter";
        if (!out.captured.empty()) {
            message += ": " + out.captured;
        }
        if (socketError(out.captured)) {
            message += " (is ydotoold running? systemctl --user start "
                       "ydotool)";
        }
        return std::unexpected(std::move(message));
    }
    return {};
}
} // namespace zenny::core
