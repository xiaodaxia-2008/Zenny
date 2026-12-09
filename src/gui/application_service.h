#pragma once

#include "../core/application_api.h"

#include <string>

namespace zenny
{

// Application capabilities exposed to chat, HTTP, WebView, and other clients.
// This is deliberately independent of QWidget so the UI can be replaced later.
class ApplicationService final
{
public:
    static ApplicationService &instance();

    nlohmann::json getAppState() const;
    nlohmann::json listTools() const;
    core::ApiResult executeTool(const std::string &name,
                                const nlohmann::json &arguments);

private:
    ApplicationService() = default;

    core::ApiResult updateConfig(const nlohmann::json &arguments);
};

} // namespace zenny
