#pragma once
#include <filesystem>
#include <string>

namespace zenny::core
{
bool replaceFile(const std::filesystem::path &source,
                 const std::filesystem::path &destination, std::string &error);
}
