#include "application_api.h"
#include "config_api.h"

#include <utility>

namespace zenny::core
{

ApplicationApi::ApplicationApi(ReadState readState, ApplyPatch applyPatch)
    : m_readState(std::move(readState)), m_applyPatch(std::move(applyPatch))
{
}

ApiResult ApplicationApi::execute(const std::string &operation,
                                  const nlohmann::json &args) const
{
    if (operation == "get_app_state") {
        return {true, "Current application state", m_readState()};
    }
    if (operation == "update_config") {
        const auto validation = validateConfigPatch(args);
        if (!validation.success) {
            return {false, validation.error};
        }
        return m_applyPatch(args);
    }
    return {false, "Unknown operation: " + operation};
}

} // namespace zenny::core
