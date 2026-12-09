#include "multipart.h"
#include <algorithm>
#include <cctype>

namespace zenny::core
{
std::expected<std::string, std::string>
multipartBoundary(std::string_view contentType)
{
    const auto trim = [](std::string_view value) {
        const auto first = value.find_first_not_of(" \t");
        if (first == std::string_view::npos) {
            return std::string_view{};
        }
        return value.substr(first, value.find_last_not_of(" \t") - first + 1);
    };
    const auto equal = [](std::string_view a, std::string_view b) {
        return a.size() == b.size() &&
               std::ranges::equal(a, b, [](unsigned char x, unsigned char y) {
                   return std::tolower(x) == y;
               });
    };
    auto separator = contentType.find(';');
    if (!equal(trim(contentType.substr(0, separator)), "multipart/form-data")) {
        return std::unexpected("expected multipart/form-data");
    }
    std::string boundary;
    while (separator != std::string_view::npos) {
        contentType.remove_prefix(separator + 1);
        bool quoted = false;
        separator = std::string_view::npos;
        for (std::size_t i = 0; i < contentType.size(); ++i) {
            if (contentType[i] == '"') {
                quoted = !quoted;
            }
            else if (contentType[i] == ';' && !quoted) {
                separator = i;
                break;
            }
        }
        if (quoted) {
            return std::unexpected("invalid multipart parameter");
        }
        auto parameter = trim(contentType.substr(0, separator));
        const auto eq = parameter.find('=');
        if (eq == std::string_view::npos ||
            !equal(trim(parameter.substr(0, eq)), "boundary"))
        {
            continue;
        }
        if (!boundary.empty()) {
            return std::unexpected("duplicate multipart boundary");
        }
        auto value = trim(parameter.substr(eq + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value.remove_prefix(1);
            value.remove_suffix(1);
        }
        if (value.empty() || value.size() > 70 || value.back() == ' ') {
            return std::unexpected("invalid multipart boundary");
        }
        for (const unsigned char c : value) {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') ||
                  std::string_view("'()+_,-./:=? ").find(c) !=
                      std::string_view::npos))
            {
                return std::unexpected("invalid multipart boundary");
            }
        }
        boundary = value;
    }
    if (boundary.empty()) {
        return std::unexpected("missing multipart boundary");
    }
    return boundary;
}

std::expected<std::vector<MultipartField>, std::string>
parseMultipart(std::span<const std::uint8_t> body, std::string_view boundary)
{
    if (body.empty() || boundary.empty() || boundary.size() > 70 ||
        boundary.find_first_of("\r\n") != std::string_view::npos)
    {
        return std::unexpected("invalid multipart boundary");
    }
    const std::string_view input(reinterpret_cast<const char *>(body.data()),
                                 body.size());
    const std::string delimiter = "--" + std::string(boundary);
    auto startBoundary =
        input.starts_with(delimiter) ? 0 : input.find("\r\n" + delimiter);
    if (startBoundary == std::string_view::npos) {
        return std::unexpected("missing multipart boundary");
    }
    if (startBoundary != 0) {
        startBoundary += 2;
    }
    std::vector<MultipartField> fields;
    std::size_t pos = startBoundary + delimiter.size();
    while (true) {
        if (input.substr(pos, 2) == "--") {
            pos += 2;
            if (pos == input.size() || input.substr(pos).starts_with("\r\n")) {
                return fields;
            }
            return std::unexpected("invalid multipart ending");
        }
        if (input.substr(pos, 2) != "\r\n") {
            return std::unexpected("invalid multipart separator");
        }
        pos += 2;
        const auto headerEnd = input.find("\r\n\r\n", pos);
        if (headerEnd == std::string_view::npos) {
            return std::unexpected("invalid multipart headers");
        }
        MultipartField field;
        auto headerPos = pos;
        while (headerPos < headerEnd) {
            auto lineEnd = input.find("\r\n", headerPos);
            if (lineEnd == std::string_view::npos || lineEnd > headerEnd) {
                lineEnd = headerEnd;
            }
            auto line = input.substr(headerPos, lineEnd - headerPos);
            const auto colon = line.find(':');
            if (colon != std::string_view::npos) {
                std::string key(line.substr(0, colon));
                std::ranges::transform(key, key.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                auto value = line.substr(colon + 1);
                const auto start = value.find_first_not_of(" \t");
                value = start == std::string_view::npos ? std::string_view{}
                                                        : value.substr(start);
                if (key == "content-type") {
                    field.contentType = value;
                }
                if (key == "content-disposition") {
                    const auto nextSemicolon = [](std::string_view s) {
                        bool quoted = false;
                        for (std::size_t i = 0; i < s.size(); ++i) {
                            if (s[i] == '"') {
                                quoted = !quoted;
                            }
                            if (s[i] == ';' && !quoted) {
                                return i;
                            }
                        }
                        return std::string_view::npos;
                    };
                    auto parameter = value.find(';');
                    while (parameter != std::string_view::npos) {
                        value.remove_prefix(parameter + 1);
                        const auto next = nextSemicolon(value);
                        auto part = value.substr(0, next);
                        const auto first = part.find_first_not_of(" \t");
                        if (first != std::string_view::npos) {
                            part.remove_prefix(first);
                        }
                        const auto eq = part.find('=');
                        if (eq != std::string_view::npos &&
                            part.size() >= eq + 3 && part[eq + 1] == '"' &&
                            part.back() == '"')
                        {
                            const auto v =
                                part.substr(eq + 2, part.size() - eq - 3);
                            if (part.substr(0, eq) == "name") {
                                field.name = v;
                            }
                            if (part.substr(0, eq) == "filename") {
                                field.fileName = v;
                            }
                        }
                        parameter = next;
                    }
                }
            }
            headerPos = lineEnd + 2;
        }
        const auto dataStart = headerEnd + 4;
        const std::string marker = "\r\n" + delimiter;
        auto next = input.find(marker, dataStart);
        while (next != std::string_view::npos) {
            const auto suffix = input.substr(next + marker.size(), 2);
            const auto after = next + marker.size();
            if (suffix == "\r\n" ||
                (suffix == "--" &&
                 (after + 2 == input.size() ||
                  input.substr(after + 2).starts_with("\r\n"))))
            {
                break;
            }
            next = input.find(marker, next + 2);
        }
        if (next == std::string_view::npos) {
            return std::unexpected("missing closing multipart boundary");
        }
        field.data.assign(body.begin() + dataStart, body.begin() + next);
        fields.push_back(std::move(field));
        pos = next + marker.size();
    }
}
} // namespace zenny::core
