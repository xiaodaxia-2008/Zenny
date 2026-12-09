#pragma once

#include "app_config_types.h"
#include "asr_service.h"

#include <expected>

namespace zenny::core
{
std::expected<AsrConfig, std::string>
makeAsrConfig(const AsrPreset &preset, std::filesystem::path modelsDir,
              std::vector<std::string> hotwords);
} // namespace zenny::core
