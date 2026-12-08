#include "core/application_api.h"
#include "core/config_api.h"
#include "core/config_store.h"
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

TEST_CASE("Configuration patches are validated without Qt")
{
    using zenny::core::validateConfigPatch;
    REQUIRE(validateConfigPatch({{"theme", "dark"}, {"pasteDelayMs", 250}})
                .success);
    REQUIRE_FALSE(validateConfigPatch(nlohmann::json::object()).success);
    REQUIRE_FALSE(validateConfigPatch({{"theme", "invalid"}}).success);
    REQUIRE_FALSE(
        validateConfigPatch({{"theme", "dark"}, {"apiServerApiKey", "secret"}})
            .success);
    REQUIRE_FALSE(validateConfigPatch({{"pasteDelayMs", 5001}}).success);
    REQUIRE_FALSE(validateConfigPatch({{"useClipboard", "true"}}).success);
}

TEST_CASE("Core API validates before calling the host")
{
    int calls = 0;
    zenny::core::ApplicationApi api(
        [] { return nlohmann::json{{"theme", "light"}}; },
        [&](const nlohmann::json &patch) {
            ++calls;
            return zenny::core::ApiResult{true, "ok", patch};
        });
    REQUIRE(api.execute("get_app_state", {}).data.at("theme") == "light");
    REQUIRE_FALSE(api.execute("update_config", {{"theme", "invalid"}}).success);
    REQUIRE(calls == 0);
    REQUIRE(api.execute("update_config", {{"theme", "dark"}}).success);
    REQUIRE(calls == 1);
    REQUIRE_FALSE(api.execute("other", {}).success);
}

TEST_CASE("Config store persists updates and excludes secrets")
{
    const auto root = std::filesystem::temp_directory_path() /
                      ("zenny-config-test-" + std::to_string(
                          std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    const auto defaults = root / "defaults.json";
    const auto user = root / "user.json";
    {
        std::ofstream file(defaults);
        file << R"({"settings":{"theme":"light","apiServerApiKey":"secret"}})";
    }
    zenny::core::ConfigStore store(defaults, user);
    std::string error;
    REQUIRE(store.load(error));
    REQUIRE_FALSE(store.state().contains("apiServerApiKey"));
    REQUIRE(store.applyPatch({{"theme", "dark"}}, error));
    REQUIRE(store.applyPatch({{"theme", "system"}}, error));
    zenny::core::ConfigStore reloaded(defaults, user);
    REQUIRE(reloaded.load(error));
    REQUIRE(reloaded.state().at("theme") == "system");
    REQUIRE_FALSE(reloaded.applyPatch({{"theme", "invalid"}}, error));
    REQUIRE(reloaded.state().at("theme") == "system");
    REQUIRE(reloaded.reset(error));
    REQUIRE(reloaded.state().at("theme") == "light");
    std::filesystem::remove(user);
    std::filesystem::remove(defaults);
    std::filesystem::remove(root);
}
