#pragma once
#include <expected>
#include <filesystem>
#include <string>

namespace zenny::core
{
std::expected<std::filesystem::path, std::string> executablePath();
}
