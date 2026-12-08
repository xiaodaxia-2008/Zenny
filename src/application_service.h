#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace zenny
{

struct ToolResult
{
    bool success = false;
    std::string message;
    nlohmann::json data = nlohmann::json::object();
};

// Application capabilities exposed to chat, HTTP, WebView, and other clients.
// This is deliberately independent of QWidget so the UI can be replaced later.
class ApplicationService final
{
public:
    static ApplicationService &instance();

    nlohmann::json getAppState() const;
    nlohmann::json listTools() const;
    ToolResult executeTool(const std::string &name,
                           const nlohmann::json &arguments);

private:
    ApplicationService() = default;

    ToolResult updateConfig(const nlohmann::json &arguments);
};

} // namespace zenny
