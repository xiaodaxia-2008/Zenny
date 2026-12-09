#pragma once
#include "app_config_types.h"
#include <expected>
#include <nlohmann/json.hpp>
#include <string>

namespace zenny::core
{
std::expected<void, std::string>
validateConfigPatch(const nlohmann::json &patch);

std::expected<AppSettings, std::string>
applyConfigPatch(const AppConfigData &config, const nlohmann::json &patch);
} // namespace zenny::core
