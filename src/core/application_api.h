#pragma once

#include <functional>
#include <nlohmann/json.hpp>
#include <string>

namespace zenny::core
{

struct ApiResult
{
    bool success = false;
    std::string message;
    nlohmann::json data = nlohmann::json::object();
};

// The host owns the runtime and persists an accepted patch. Neither this
// interface nor its implementation depends on a UI or event-loop framework.
class ApplicationApi final
{
public:
    using ReadState = std::function<nlohmann::json()>;
    using ApplyPatch = std::function<ApiResult(const nlohmann::json &)>;

    ApplicationApi(ReadState readState, ApplyPatch applyPatch);
    ApiResult execute(const std::string &operation,
                      const nlohmann::json &args) const;

private:
    ReadState m_readState;
    ApplyPatch m_applyPatch;
};

} // namespace zenny::core
