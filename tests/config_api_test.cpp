#include "core/application_api.h"
#include "core/config_api.h"
#include "core/config_store.h"
#include "core/http_client.h"
#include "core/llm_service.h"
#include "core/multipart.h"
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

TEST_CASE("Multipart preserves binary data containing boundary-like bytes")
{
    const std::string data =
        "--boundary\r\nContent-Disposition: form-data; filename=\"a;b.wav\"; "
        "name=\"file\"\r\nContent-Type: audio/wav\r\n\r\n"
        "abc\r\n--boundary-not-a-delimiter\r\nxyz\r\n--boundary--\r\n";
    const auto bytes = std::span(
        reinterpret_cast<const std::uint8_t *>(data.data()), data.size());
    const auto parsed = zenny::core::parseMultipart(bytes, "boundary");
    REQUIRE(parsed);
    REQUIRE(parsed->size() == 1);
    CHECK(parsed->front().name == "file");
    CHECK(parsed->front().fileName == "a;b.wav");
    CHECK(
        std::string(parsed->front().data.begin(), parsed->front().data.end()) ==
        "abc\r\n--boundary-not-a-delimiter\r\nxyz");
    CHECK_FALSE(zenny::core::parseMultipart(bytes, "missing"));
    std::string binary =
        "--b\r\nContent-Disposition: form-data; name=\"file\"\r\n\r\n";
    binary.append("a\0b", 3);
    binary += "\r\n--b--\r\nepilogue";
    const auto binaryResult = zenny::core::parseMultipart(
        {reinterpret_cast<const std::uint8_t *>(binary.data()), binary.size()},
        "b");
    REQUIRE(binaryResult);
    REQUIRE(binaryResult->front().data.size() == 3);
    CHECK(binaryResult->front().data[1] == 0);
}

TEST_CASE("Multipart content type extracts a validated boundary")
{
    using zenny::core::multipartBoundary;
    const auto result = multipartBoundary(
        "Multipart/Form-Data; charset=utf-8; BOUNDARY=\"abc-123\"; x=y");
    REQUIRE(result);
    CHECK(*result == "abc-123");
    CHECK_FALSE(multipartBoundary("text/plain; boundary=abc"));
    CHECK_FALSE(
        multipartBoundary("multipart/form-data; boundary=abc; boundary=def"));
    CHECK_FALSE(multipartBoundary("multipart/form-data; boundary=\"abc"));
    CHECK_FALSE(multipartBoundary("multipart/form-data; boundary=bad@value"));
}

TEST_CASE("JSON media type validation rejects prefix matches")
{
    using zenny::core::isJsonContentType;
    REQUIRE(isJsonContentType(" Application/JSON ; charset=utf-8"));
    REQUIRE(isJsonContentType("application/json"));
    REQUIRE_FALSE(isJsonContentType("application/jsonp"));
    REQUIRE_FALSE(isJsonContentType("application/json-seq"));
    REQUIRE_FALSE(isJsonContentType(""));
}

TEST_CASE("LLM service uses typed configuration and reports failures")
{
    class FakeHttp final : public zenny::core::HttpClient
    {
    public:
        zenny::core::HttpRequest last;
        zenny::core::HttpResponse response;

        zenny::core::HttpResponse get(const zenny::core::HttpRequest &) override
        {
            return {};
        }

        zenny::core::HttpResponse
        post(const zenny::core::HttpRequest &request) override
        {
            last = request;
            return response;
        }
    } http;

    zenny::core::LlmConfig config{
        "http://localhost/test",  "model", "secret", "Context: {{context}}",
        "{{input}} {{hotwords}}", true};
    http.response = {
        200,
        R"({"choices":[{"message":{"content":"<think>x</think> \"润色\""}}],"usage":{"total_tokens":42}})",
        {}};
    const auto result =
        zenny::core::polishText(http, config, "原文", "上下文", "词语");
    REQUIRE(result.has_value());
    REQUIRE(result->text == "润色");
    REQUIRE(result->usage.has_value());
    REQUIRE(result->usage->totalTokens == 42);
    const auto request = nlohmann::json::parse(http.last.body);
    REQUIRE(request["messages"][0]["content"] == "Context: 上下文");
    REQUIRE(request["messages"][1]["content"] == "原文 词语");
    REQUIRE(request["chat_template_kwargs"]["enable_thinking"] == false);
    REQUIRE(http.last.headers.at("Authorization") == "Bearer secret");
    http.response = {
        200,
        R"({"choices":[{"message":{"content":"<think>x</think>　\" 润色　\"　"}}]})",
        {}};
    const auto cleaned = zenny::core::polishText(http, config, "原文", {}, {});
    REQUIRE(cleaned);
    REQUIRE(cleaned->text == "润色");
    http.response = {503, {}, "unavailable"};
    const auto failure = zenny::core::polishText(http, config, "text", {}, {});
    REQUIRE_FALSE(failure.has_value());
    REQUIRE(failure.error().find("503") != std::string::npos);
}

TEST_CASE("Configuration patches are validated without Qt")
{
    using zenny::core::validateConfigPatch;
    REQUIRE(validateConfigPatch({{"theme", "dark"}, {"pasteDelayMs", 250}})
                .has_value());
    REQUIRE_FALSE(validateConfigPatch(nlohmann::json::object()).has_value());
    REQUIRE_FALSE(validateConfigPatch({{"theme", "invalid"}}).has_value());
    REQUIRE_FALSE(
        validateConfigPatch({{"theme", "dark"}, {"apiServerApiKey", "secret"}})
            .has_value());
    REQUIRE_FALSE(validateConfigPatch({{"pasteDelayMs", 5001}}).has_value());
    REQUIRE_FALSE(validateConfigPatch({{"useClipboard", "true"}}).has_value());
    REQUIRE(validateConfigPatch({{"hotwords", {"语音", "Zenny"}}}));
    REQUIRE_FALSE(validateConfigPatch({{"hotwords", {"bad\nword"}}}));
    REQUIRE_FALSE(validateConfigPatch({{"hotwords", {123}}}));
    REQUIRE(validateConfigPatch({{"ttsProvider", "edge"},
                                 {"ttsEdgeVoice", "zh-CN-XiaoxiaoNeural"},
                                 {"ocrEnglishWordsOnly", true}}));
    REQUIRE_FALSE(validateConfigPatch({{"ttsProvider", "invalid"}}));
    REQUIRE_FALSE(validateConfigPatch({{"ttsEdgeVoice", ""}}));
    REQUIRE(validateConfigPatch(
        {{"llmProviderId", "custom"}, {"llmUserPrompt", "{{input}}"}}));
    REQUIRE_FALSE(
        validateConfigPatch({{"llmSystemPrompt", std::string(16001, 'x')}}));
}

TEST_CASE("Core API validates before calling the host")
{
    int calls = 0;
    zenny::core::ApplicationApi api(
        [] { return nlohmann::json{{"theme", "light"}}; },
        [&](const nlohmann::json &patch) {
            ++calls;
            return zenny::core::ApiResult(
                zenny::core::ApiResponse{"ok", patch});
        });
    REQUIRE(api.execute("get_app_state", {})->data.at("theme") == "light");
    REQUIRE_FALSE(api.execute("update_config", {{"theme", "invalid"}}));
    REQUIRE(calls == 0);
    REQUIRE(api.execute("update_config", {{"theme", "dark"}}));
    REQUIRE(calls == 1);
    REQUIRE_FALSE(api.execute("other", {}));
}

TEST_CASE("Bearer authentication preserves key case")
{
    REQUIRE(zenny::core::authorizeBearer("", ""));
    REQUIRE(zenny::core::authorizeBearer("bEaReR AbC", "AbC"));
    REQUIRE_FALSE(zenny::core::authorizeBearer("Bearer abc", "AbC"));
    REQUIRE_FALSE(zenny::core::authorizeBearer("Bearer AbC ", "AbC"));
    REQUIRE_FALSE(zenny::core::authorizeBearer("Basic AbC", "AbC"));
}

TEST_CASE("Typed GUI settings use core configuration validation")
{
    zenny::AppConfigData config;
    config.asrPresets.emplace("known", zenny::AsrPreset{});
    const auto updated =
        zenny::core::applyConfigPatch(config, {{"asrProviderId", "known"},
                                               {"theme", "dark"},
                                               {"triggerHotkey", "F8"},
                                               {"hotwords", {"语音"}}});
    REQUIRE(updated);
    REQUIRE(updated->asrProviderId == "known");
    REQUIRE(updated->theme == "dark");
    REQUIRE(updated->triggerHotkey == "F8");
    REQUIRE(updated->hotwords == std::vector<std::string>{"语音"});
    REQUIRE_FALSE(
        zenny::core::applyConfigPatch(config, {{"asrProviderId", "missing"}}));
    REQUIRE_FALSE(
        zenny::core::applyConfigPatch(config, {{"theme", "invalid"}}));
}

TEST_CASE("Core API requires explicit confirmation before resetting")
{
    int resets = 0;
    zenny::core::ApplicationApi api(
        [] { return nlohmann::json::object(); },
        [](const nlohmann::json &) {
            return zenny::core::ApiResult(zenny::core::ApiResponse{});
        },
        [&] {
            ++resets;
            return zenny::core::ApiResult(
                zenny::core::ApiResponse{"reset", nlohmann::json::object()});
        });
    REQUIRE_FALSE(api.execute("reset_config", {}));
    REQUIRE(resets == 0);
    REQUIRE(api.execute("reset_config", {{"confirmed", true}}));
    REQUIRE(resets == 1);
}

TEST_CASE("Config store persists updates and excludes secrets")
{
    const auto root =
        std::filesystem::temp_directory_path() /
        ("zenny-config-test-" +
         std::to_string(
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
    const auto baseline = store.document();
    REQUIRE(store.applyPatch({{"theme", "dark"}}, error));
    auto stale = baseline;
    stale["settings"]["theme"] = "system";
    REQUIRE_FALSE(store.mergeDocument(baseline, stale));
    REQUIRE(store.state().at("theme") == "dark");
    stale = baseline;
    stale["settings"]["language"] = "zh";
    const auto merged = store.mergeDocument(baseline, stale);
    REQUIRE(merged);
    REQUIRE(merged->at("settings").at("theme") == "dark");
    REQUIRE(merged->at("settings").at("language") == "zh");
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

TEST_CASE("Config store accepts embedded defaults for Qt resource adapters")
{
    const auto root =
        std::filesystem::temp_directory_path() /
        ("zenny-embedded-config-test-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto user = root / "nested" / "user.json";
    zenny::core::ConfigStore store(
        nlohmann::json{{"settings", {{"theme", "light"}}}}, user);
    std::string error;
    REQUIRE(store.load(error));
    REQUIRE(store.document()["settings"]["theme"] == "light");
    REQUIRE(store.replaceDocument(
        nlohmann::json{{"settings", {{"theme", "dark"}}}}, error));
    zenny::core::ConfigStore reloaded(
        nlohmann::json{{"settings", {{"theme", "light"}}}}, user);
    REQUIRE(reloaded.load(error));
    REQUIRE(reloaded.document()["settings"]["theme"] == "dark");
    std::filesystem::remove_all(root);
}

TEST_CASE("CPR HTTP client reports transport errors without Qt")
{
    zenny::core::CprHttpClient client;
    zenny::core::HttpRequest request;
    request.url = "http://127.0.0.1:1/unreachable";
    request.timeout = std::chrono::milliseconds(200);
    const auto response = client.post(request);
    REQUIRE(response.status == 0);
    REQUIRE_FALSE(response.error.empty());
}
