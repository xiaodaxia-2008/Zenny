#include "core/application_api.h"
#include "core/config_api.h"
#include "core/llm_service.h"
#include "core/shell_tool.h"

#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>

int main()
{
    using namespace zenny::core;
    const auto require = [](bool value, const char *message) {
        if (!value) {
            throw std::runtime_error(message);
        }
    };

    // Defaults of the general assistant.
    auto defaults = chatOptionsFromSettings(nlohmann::json::object());
    require(defaults.zennyTools, "Zenny tools should be enabled by default");
    require(!defaults.shellTool, "Shell tool should be disabled by default");
    require(defaults.reasoningEffort == "default",
            "Reasoning effort should default to default");
    require(defaults.requireShellApproval,
            "Shell commands should require approval by default");
    require(defaults.mcpServers.empty(), "MCP servers should be empty by default");

    // Settings overrides and MCP parsing.
    const nlohmann::json settings = {
        {"assistantZennyTools", false},
        {"assistantShellTool", true},
        {"assistantShellApproval", "always"},
        {"assistantReasoningEffort", "high"},
        {"mcpServers",
         nlohmann::json::array(
             {{{"name", "filesystem"},
               {"transport", "stdio"},
               {"command", "npx"},
               {"args", {"-y", "@modelcontextprotocol/server-filesystem"}},
               {"env", {{"TOKEN", "abc"}}}},
              {{"name", "remote"},
               {"transport", "streamable_http"},
               {"url", "https://example.com/mcp"},
               {"headers", {{"Authorization", "Bearer x"}}}},
              {{"name", "legacy"},
               {"transport", "sse"},
               {"url", "http://127.0.0.1:9000/sse"},
               {"enabled", false}}})}};
    const auto options = chatOptionsFromSettings(settings);
    require(!options.zennyTools, "Zenny tools should follow the setting");
    require(options.shellTool, "Shell tool should follow the setting");
    require(!options.requireShellApproval,
            "Approval should be disabled when set to always");
    require(options.reasoningEffort == "high",
            "Reasoning effort should follow the setting");
    require(options.mcpServers.size() == 3, "Three MCP servers expected");
    require(options.mcpServers[0].transport == "stdio",
            "stdio transport expected");
    require(options.mcpServers[0].command == "npx", "stdio command expected");
    require(options.mcpServers[0].args.size() == 2, "stdio args expected");
    require(options.mcpServers[0].env.at("TOKEN") == "abc",
            "stdio env expected");
    require(options.mcpServers[1].transport == "http",
            "streamable_http should normalize to http");
    require(options.mcpServers[1].url == "https://example.com/mcp",
            "http url expected");
    require(options.mcpServers[1].headers.at("Authorization") == "Bearer x",
            "http headers expected");
    require(options.mcpServers[2].transport == "sse",
            "sse transport expected");
    require(!options.mcpServers[2].enabled, "disabled flag should be parsed");

    auto rawState = settings;
    rawState.update({{"language", "zh"},
                     {"activeMode", "asr_only"},
                     {"triggerHotkey", "RightCtrl"},
                     {"restoreClipboard", true},
                     {"pasteDelayMs", 200},
                     {"overlayOpacity", 1},
                     {"apiKey", "secret"},
                     {"llmPresets", {{"provider", {{"apiKey", "secret"}}}}},
                     {"llmProviderId", "private-provider"},
                     {"llmSystemPrompt", "internal prompt"},
                     {"hotwords", {"private term"}},
                     {"wakeWordModelUrl", "https://example.test/private"},
                     {"futureSetting", "unknown field"},
                     {"ttsEdgeVoice", {{"token", "secret"}}}});
    const nlohmann::json expectedState = {{"language", "zh"},
                                          {"activeMode", "asr_only"},
                                          {"triggerHotkey", "RightCtrl"},
                                          {"restoreClipboard", true},
                                          {"pasteDelayMs", 200},
                                          {"overlayOpacity", 1}};
    require(assistantConfigState(rawState) == expectedState,
            "Assistant state must expose only allowlisted settings of the "
            "expected type");
    require(assistantConfigState(nullptr) == nlohmann::json::object(),
            "Unknown state shape must disclose nothing");

    // Configuration validation.
    require(validateConfigPatch({{"assistantZennyTools", true}}).has_value(),
            "assistantZennyTools should be valid");
    require(validateConfigPatch({{"assistantShellTool", false}}).has_value(),
            "assistantShellTool should be valid");
    require(
        validateConfigPatch({{"assistantShellApproval", "ask"}}).has_value(),
        "assistantShellApproval ask should be valid");
    require(validateConfigPatch({{"assistantReasoningEffort", "high"}})
                .has_value(),
            "assistantReasoningEffort high should be valid");
    require(!validateConfigPatch({{"assistantReasoningEffort", "extreme"}})
                 .has_value(),
            "unknown reasoning effort should be rejected");
    require(
        validateConfigPatch(settings).has_value(),
        "full assistant settings should be valid");
    require(!validateConfigPatch(
                 {{"mcpServers",
                   nlohmann::json::array({{{"name", "bad"},
                                            {"transport", "http"},
                                            {"url", "ftp://example.com"}}})}})
                 .has_value(),
            "non-http MCP url should be rejected");
    require(!validateConfigPatch(
                 {{"mcpServers",
                   nlohmann::json::array({{{"name", "bad"},
                                            {"transport", "stdio"}}})}})
                 .has_value(),
            "stdio MCP server without command should be rejected");
    require(!validateConfigPatch(
                 {{"mcpServers",
                   nlohmann::json::array(
                       {{{"name", "dup"}, {"transport", "stdio"}, {"command", "x"}},
                        {{"name", "dup"}, {"transport", "stdio"}, {"command", "y"}}})}})
                 .has_value(),
            "duplicate MCP server names should be rejected");
    require(!validateConfigPatch({{"assistantShellApproval", "never"}})
                 .has_value(),
            "unknown approval mode should be rejected");

    // UTF-8 safe truncation.
    bool truncated = false;
    require(truncateShellOutput("你好世界", 4, truncated) == "你" && truncated,
            "truncation should not split a UTF-8 code point");
    require(truncateShellOutput("abc", 0, truncated) == "abc" && !truncated,
            "maxBytes 0 should disable truncation");
    require(truncateShellOutput("abc", 10, truncated) == "abc" && !truncated,
            "short text should not be truncated");

    // Shell execution: stdout, exit code, working directory.
    ShellCommandOptions shellOptions;
    shellOptions.timeoutMs = 15000;
    const auto echoed = runShellCommand("echo zenny-shell-ok", shellOptions);
    require(echoed.launched, "shell command should launch");
    require(echoed.exitCode == 0, "echo should succeed");
    require(echoed.stdoutText.find("zenny-shell-ok") != std::string::npos,
            "stdout should contain echoed text");

    const auto failing = runShellCommand("exit 7", shellOptions);
    require(failing.launched, "failing command should launch");
    require(!failing.timedOut, "failing command should not time out");
    require(failing.exitCode == 7, "exit code should be preserved");

    const auto uniqueDir =
        std::filesystem::temp_directory_path() /
        ("zenny-shell-test-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(uniqueDir);
    struct Cleanup
    {
        std::filesystem::path path;
        ~Cleanup()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{uniqueDir};
    shellOptions.workingDirectory = uniqueDir;
    const auto printed = runShellCommand("pwd", shellOptions);
    require(printed.launched && printed.exitCode == 0,
            "pwd should succeed");
    require(printed.stdoutText.find(uniqueDir.filename().string()) !=
                std::string::npos,
            "working directory should be used");
}
