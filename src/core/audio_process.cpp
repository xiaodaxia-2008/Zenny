#include "audio_process.h"

#include "executable_path.h"

// Boost.Process takes std::filesystem paths and std::error_code with this,
// instead of their Boost counterparts.
#define BOOST_PROCESS_USE_STD_FS
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/process/v2/process.hpp>
#include <boost/system/error_code.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace zenny::core
{
namespace
{
/*
 * A launcher setting of the child process: a program started without a
 * console (the GUI) would give ffmpeg a console window of its own on Windows,
 * so it is created without one. The launcher of the other platforms has no
 * creation flags, and this does nothing there.
 */
struct HideChildWindow
{
    template <typename Launcher, typename Path, typename CommandLine>
    boost::system::error_code on_setup(Launcher &launcher, const Path &,
                                       const CommandLine &) const
    {
        if constexpr (requires { launcher.creation_flags; }) {
            launcher.creation_flags |= 0x08000000u; // CREATE_NO_WINDOW
        }
        return {};
    }
};

// ffmpeg is looked up next to the program, then in PATH: the launchers start
// the path they are given.
std::filesystem::path findFfmpeg()
{
    std::vector<std::filesystem::path> directories;
    if (const auto executable = executablePath(); executable) {
        directories.push_back(executable->parent_path());
    }
    if (const char *path = std::getenv("PATH"); path && path[0]) {
        // The list separator follows the path separator of the system.
        const char separator =
            std::filesystem::path::preferred_separator == '\\' ? ';' : ':';
        std::string directory;
        for (const char *character = path;; ++character) {
            if (*character != separator && *character != '\0') {
                directory += *character;
                continue;
            }
            if (!directory.empty()) {
                directories.emplace_back(directory);
            }
            directory.clear();
            if (*character == '\0') {
                break;
            }
        }
    }
    for (const auto &entry : directories) {
        for (const char *name : {"ffmpeg", "ffmpeg.exe"}) {
            std::error_code error;
            const std::filesystem::path candidate = entry / name;
            if (std::filesystem::is_regular_file(candidate, error)) {
                return candidate;
            }
        }
    }
    return {};
}

std::vector<std::string> decoderArguments(const std::filesystem::path &input,
                                          const std::filesystem::path &output,
                                          AudioDecoderOutput format)
{
    std::vector<std::string> arguments{"-nostdin",     "-hide_banner", "-v",
                                       "error",        "-y",           "-i",
                                       input.string(), "-map",         "0:a:0"};
    switch (format) {
    case AudioDecoderOutput::SourceFormatWav:
        arguments.insert(arguments.end(), {"-c:a", "pcm_s16le", "-f", "wav",
                                           "-fs", "2147483648"});
        break;
    case AudioDecoderOutput::Mp3:
        arguments.insert(arguments.end(),
                         {"-c:a", "libmp3lame", "-b:a", "128k", "-f", "mp3"});
        break;
    case AudioDecoderOutput::M4a:
        arguments.insert(arguments.end(),
                         {"-c:a", "aac", "-b:a", "128k", "-movflags",
                          "+faststart", "-f", "mp4"});
        break;
    case AudioDecoderOutput::RecognitionPcm:
    default:
        arguments.insert(arguments.end(), {"-ac", "1", "-ar", "16000", "-f",
                                           "s16le", "-fs", "19200002"});
        break;
    }
    arguments.push_back(output.string());
    return arguments;
}
} // namespace

void runAudioDecoder(const std::filesystem::path &input,
                     const std::filesystem::path &output,
                     AudioDecoderOutput format,
                     std::chrono::milliseconds timeout)
{
    const std::filesystem::path ffmpeg = findFfmpeg();
    if (ffmpeg.empty()) {
        throw std::runtime_error(
            "cannot start ffmpeg; install it and add it to PATH");
    }
    boost::asio::io_context context;
    boost::process::v2::process child(context, ffmpeg,
                                      decoderArguments(input, output, format),
                                      HideChildWindow{});
    bool finished = false;
    int exitCode = -1;
    boost::asio::steady_timer deadline(context);
    deadline.expires_after(timeout);
    child.async_wait([&](auto error, int code) {
        if (!error) {
            finished = true;
            exitCode = code;
        }
        deadline.cancel();
    });
    deadline.async_wait([&](auto error) {
        if (!error && !finished) {
            boost::system::error_code ignored;
            child.terminate(ignored);
        }
    });
    context.run();
    if (!finished) {
        throw std::runtime_error("audio decoder timed out");
    }
    if (exitCode != 0) {
        throw std::runtime_error("ffmpeg could not decode the audio; ensure "
                                 "ffmpeg is installed");
    }
}
} // namespace zenny::core
