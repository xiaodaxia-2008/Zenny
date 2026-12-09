#include "../core/audio_process.h"
#include <chrono>
#include <signal.h>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace zenny::core
{
void runAudioDecoder(const std::filesystem::path &input,
                     const std::filesystem::path &output,
                     AudioDecoderOutput format,
                     std::chrono::milliseconds timeout)
{
    const auto in = input.string(), out = output.string();
    const auto pid = fork();
    if (pid < 0) {
        throw std::runtime_error("cannot start ffmpeg");
    }
    if (pid == 0) {
        if (format == AudioDecoderOutput::Mp3 ||
            format == AudioDecoderOutput::M4a)
        {
            const char *codec =
                format == AudioDecoderOutput::Mp3 ? "libmp3lame" : "aac";
            const char *container =
                format == AudioDecoderOutput::Mp3 ? "mp3" : "mp4";
            execlp("ffmpeg", "ffmpeg", "-nostdin", "-hide_banner", "-v",
                   "error", "-y", "-i", in.c_str(), "-map", "0:a:0", "-c:a",
                   codec, "-b:a", "128k", "-f", container, out.c_str(),
                   static_cast<char *>(nullptr));
            _exit(127);
        }
        if (format == AudioDecoderOutput::SourceFormatWav) {
            execlp("ffmpeg", "ffmpeg", "-nostdin", "-hide_banner", "-v",
                   "error", "-y", "-i", in.c_str(), "-map", "0:a:0", "-c:a",
                   "pcm_s16le", "-f", "wav", "-fs", "2147483648", out.c_str(),
                   static_cast<char *>(nullptr));
            _exit(127);
        }
        execlp("ffmpeg", "ffmpeg", "-nostdin", "-hide_banner", "-v", "error",
               "-y", "-i", in.c_str(), "-map", "0:a:0", "-ac", "1", "-ar",
               "16000", "-f", "s16le", "-fs", "19200002", out.c_str(),
               static_cast<char *>(nullptr));
        _exit(127);
    }
    int status = 0;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        const auto result = waitpid(pid, &status, WNOHANG);
        if (result == pid) {
            break;
        }
        if (result < 0) {
            throw std::runtime_error("cannot wait for ffmpeg");
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            throw std::runtime_error("audio decoder timed out");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        throw std::runtime_error(
            "ffmpeg could not decode the audio; ensure ffmpeg is installed");
    }
}
} // namespace zenny::core
