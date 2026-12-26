#pragma once

#include <expected>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace zenny::core
{
bool isJsonContentType(std::string_view contentType);
bool authorizeBearer(std::string_view authorization, std::string_view apiKey);
nlohmann::json assistantConfigState(const nlohmann::json &state);

struct ApiResponse
{
    std::string message;
    nlohmann::json data = nlohmann::json::object();
};

using ApiResult = std::expected<ApiResponse, std::string>;

// The host owns the runtime and persists an accepted patch. Neither this
// interface nor its implementation depends on a UI or event-loop framework.
class ApplicationApi final
{
public:
    using ReadState = std::function<nlohmann::json()>;
    using ApplyPatch = std::function<ApiResult(const nlohmann::json &)>;
    using ResetConfig = std::function<ApiResult()>;
    using SearchHistory = std::function<ApiResult(const nlohmann::json &)>;

    ApplicationApi(ReadState readState, ApplyPatch applyPatch,
                   ResetConfig resetConfig = {},
                   SearchHistory searchHistory = {});
    void setSearchHistory(SearchHistory searchHistory);
    ApiResult execute(const std::string &operation,
                      const nlohmann::json &args) const;

private:
    ReadState m_readState;
    ApplyPatch m_applyPatch;
    ResetConfig m_resetConfig;
    SearchHistory m_searchHistory;
};

} // namespace zenny::core
