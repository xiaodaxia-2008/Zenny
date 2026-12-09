#include "../core/audio_process.h"
#include <stdexcept>
#include <string>
#include <windows.h>

namespace zenny::core
{
void runAudioDecoder(const std::filesystem::path &input,
                     const std::filesystem::path &output,
                     AudioDecoderOutput format,
                     std::chrono::milliseconds timeout)
{
    // Paths are created by the service; no user-controlled command line is
    // used.
    std::wstring command =
        L"ffmpeg.exe -nostdin -hide_banner -v error -y -i \"" +
        input.wstring() + L"\" -map 0:a:0 " +
        (format == AudioDecoderOutput::RecognitionPcm
             ? L"-ac 1 -ar 16000 -f s16le -fs 19200002 "
         : format == AudioDecoderOutput::SourceFormatWav
             ? L"-c:a pcm_s16le -f wav -fs 2147483648 "
         : format == AudioDecoderOutput::Mp3
             ? L"-c:a libmp3lame -b:a 128k -f mp3 "
             : L"-c:a aac -b:a 128k -movflags +faststart -f mp4 ") +
        L"\"" + output.wstring() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
    {
        throw std::runtime_error(
            "cannot start ffmpeg; install it and add it to PATH");
    }
    CloseHandle(process.hThread);
    const auto wait = WaitForSingleObject(process.hProcess,
                                          static_cast<DWORD>(timeout.count()));
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, INFINITE);
        CloseHandle(process.hProcess);
        throw std::runtime_error("audio decoder timed out");
    }
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hProcess);
    if (exitCode != 0) {
        throw std::runtime_error("ffmpeg could not decode the audio");
    }
}
} // namespace zenny::core
