#pragma once

#include "../core/service_runtime.h"

namespace zenny
{
std::expected<core::ServiceTranscription, std::string>
transcribeWithGuiRecognizer(std::span<const std::uint8_t> audio,
                            std::stop_token cancellation);
}
