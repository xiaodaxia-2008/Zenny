#pragma once
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace zenny::core
{
struct MultipartField
{
    std::string name;
    std::string fileName;
    std::string contentType;
    std::vector<std::uint8_t> data;
};

std::expected<std::string, std::string>
multipartBoundary(std::string_view contentType);

std::expected<std::vector<MultipartField>, std::string>
parseMultipart(std::span<const std::uint8_t> body, std::string_view boundary);
} // namespace zenny::core
