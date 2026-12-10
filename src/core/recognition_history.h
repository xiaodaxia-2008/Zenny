#pragma once

#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace zenny::core
{
struct HistoryEntry
{
    int id = 0;
    std::string text;
    std::string createdAt;
};

class RecognitionHistory final
{
public:
    static std::expected<std::unique_ptr<RecognitionHistory>, std::string>
    open(const std::filesystem::path &path);
    ~RecognitionHistory();

    std::expected<void, std::string> add(std::string_view text,
                                         std::string_view createdAt);
    std::expected<void, std::string> update(int id, std::string_view text);
    std::expected<void, std::string> remove(int id);
    std::expected<void, std::string> clear();
    std::expected<std::vector<HistoryEntry>, std::string>
    entries(int offset, int limit) const;
    std::expected<std::vector<HistoryEntry>, std::string>
    search(std::string_view query, int offset, int limit) const;

private:
    RecognitionHistory();
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace zenny::core
