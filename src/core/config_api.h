#pragma once
#include <nlohmann/json.hpp>
#include <string>

namespace zenny::core
{
struct ValidationResult
{
    bool success;
    std::string error;
};

ValidationResult validateConfigPatch(const nlohmann::json &patch);
} // namespace zenny::core
