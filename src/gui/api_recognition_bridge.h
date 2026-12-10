#pragma once

#include "../core/service_runtime.h"

class QImage;

namespace zenny
{
core::ServiceStreamingRecognizer makeGuiStreamingRecognizer();
core::ServiceRecordingReservation makeGuiRecordingReservation();
std::expected<core::ServiceTranscription, std::string>
transcribeWithGuiRecognizer(std::span<const std::uint8_t> audio,
                            std::stop_token cancellation);
std::expected<core::PpOcrResult, std::string>
recognizeWithGuiRecognizer(const QImage &image, std::stop_token cancellation);
std::expected<core::PpOcrResult, std::string>
recognizeWithGuiRecognizer(std::span<const std::uint8_t> image,
                           std::stop_token cancellation);
} // namespace zenny
