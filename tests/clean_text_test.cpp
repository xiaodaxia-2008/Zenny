#include "core/ocr_artifact.h"
#include "core/text_filter.h"
#include "gui/clean_text.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("OCR artifact detection rejects digit and case corruption")
{
    using zenny::core::looksLikeOcrArtifact;
    CHECK(looksLikeOcrArtifact("1234"));
    CHECK(looksLikeOcrArtifact("Ta1kInput"));
    CHECK(looksLikeOcrArtifact("SYStem"));
    CHECK(looksLikeOcrArtifact("rrandom"));
    CHECK_FALSE(looksLikeOcrArtifact("voice_pipeline"));
    CHECK_FALSE(looksLikeOcrArtifact("OCRresult"));
    CHECK_FALSE(looksLikeOcrArtifact("正常中文"));
}

TEST_CASE("OCR token filtering respects categories and stop words")
{
    using zenny::core::OcrTokenKind;
    using zenny::core::shouldKeepOcrToken;
    CHECK(shouldKeepOcrToken(OcrTokenKind::Path, "src/voice_pipeline.cpp"));
    CHECK_FALSE(shouldKeepOcrToken(OcrTokenKind::Path, "src/Ta1k.cpp"));
    CHECK(shouldKeepOcrToken(OcrTokenKind::Version, "v2.3"));
    CHECK(shouldKeepOcrToken(OcrTokenKind::Word, "Zenny"));
    CHECK_FALSE(shouldKeepOcrToken(OcrTokenKind::Word, "about"));
}

TEST_CASE(
    "Core Unicode normalization handles compatibility text and invalid UTF-8")
{
    const auto normalized = zenny::core::normalizeCompatibility("ＡＢＣ ①");
    REQUIRE(normalized);
    CHECK(*normalized == "ABC 1");
    CHECK_FALSE(zenny::core::normalizeCompatibility(std::string("\xff", 1)));
    const auto embedded = zenny::core::normalizeCompatibility(
        std::string_view("Ａ\0Ｂ", sizeof("Ａ\0Ｂ") - 1));
    REQUIRE(embedded);
    CHECK(*embedded == std::string("A\0B", 3));
    const auto ocr =
        zenny::core::normalizeOcrText("　正 \n 在 识 别  test\tword　");
    REQUIRE(ocr);
    CHECK(*ocr == "正在识别 test word");
    CHECK_FALSE(zenny::core::normalizeOcrText(std::string("\xff", 1)));
}

TEST_CASE("OCR context filtering preserves useful normalized terms")
{
    using zenny::extractOcrWords;

    CHECK(extractOcrWords(QStringLiteral("正 在 识 别")) ==
          QStringLiteral("正在识别"));
    CHECK(extractOcrWords(QStringLiteral("Ｚｅｎｎｙ Zenny")) ==
          QStringLiteral("Zenny"));
    CHECK(extractOcrWords(QStringLiteral("voice_pipeline")) ==
          QStringLiteral("voice_pipeline"));
    CHECK(extractOcrWords(QStringLiteral("v2.3 V2.3")) ==
          QStringLiteral("v2.3"));
    CHECK(extractOcrWords(QStringLiteral("the and system")) ==
          QStringLiteral("system"));
    CHECK(extractOcrWords(QStringLiteral("123 456 !")).isEmpty());
}

TEST_CASE("Core OCR tokenization removes short and common Chinese terms")
{
    const auto tokens =
        zenny::core::extractCjkOcrTokens("一个 测试内容 A 汉 语音识别");
    REQUIRE(tokens.size() == 2);
    CHECK(tokens[0] == "测试内容");
    CHECK(tokens[1] == "语音识别");
}

TEST_CASE("Core OCR version extraction respects word boundaries")
{
    const auto versions =
        zenny::core::extractOcrVersions("v1.2 V12.34.5 xv3.4 _v4.5 v5 v6.7x");
    REQUIRE(versions.size() == 3);
    CHECK(versions[0] == "v1.2");
    CHECK(versions[1] == "V12.34.5");
    CHECK(versions[2] == "v6.7");
}

TEST_CASE("Core OCR word extraction respects ASCII word boundaries")
{
    const auto words = zenny::core::extractOcrAlphanumericWords(
        "中文hello世界 test abcde, abc12 _hidden hidden_ 123word CamelCase");
    REQUIRE(words.size() == 4);
    CHECK(words[0] == "hello");
    CHECK(words[1] == "abcde");
    CHECK(words[2] == "abc12");
    CHECK(words[3] == "CamelCase");
}

TEST_CASE("Core OCR identifier extraction preserves matching order")
{
    const auto tokens = zenny::core::extractOcrIdentifiers(
        "VoicePipeline voicePipeline voice_pipeline AbC abc");
    REQUIRE(tokens.size() == 3);
    CHECK(tokens[0] == "VoicePipeline");
    CHECK(tokens[1] == "voicePipeline");
    CHECK(tokens[2] == "voice_pipeline");
}

TEST_CASE("Core OCR path extraction and broken identifiers")
{
    const auto paths =
        zenny::core::extractOcrPaths("open src/voice.cpp, config.json");
    REQUIRE(paths.size() == 2);
    CHECK(paths[0] == "src/voice.cpp");
    CHECK(paths[1] == "config.json");
    const auto enclosed = zenny::core::extractOcrPaths("文件（config.json）");
    REQUIRE(enclosed.size() == 1);
    CHECK(enclosed[0] == "config.json");
    const auto identifiers = zenny::core::extractBrokenOcrIdentifiers(
        "voice_p ipeline_controller.cpp");
    REQUIRE(identifiers.size() == 1);
    CHECK(identifiers[0] == "voice_pipeline_controller.cpp");
}

TEST_CASE("extractEnglishWords keeps only English words with 3+ letters")
{
    using zenny::extractEnglishWords;

    // Chinese words are removed entirely.
    CHECK(extractEnglishWords(QString::fromUtf8("这是一段中文 hello 世界")) ==
          QStringLiteral("hello"));
    // Chinese adjacent to English without spaces still splits words.
    CHECK(extractEnglishWords(QString::fromUtf8("请运行build命令")) ==
          QStringLiteral("build"));

    // Words shorter than 3 letters are removed.
    CHECK(extractEnglishWords(QStringLiteral("a an to word abc")) ==
          QStringLiteral("word abc"));
    CHECK(extractEnglishWords(QStringLiteral("ab abc abcd")) ==
          QStringLiteral("abc abcd"));

    // Exactly 3 letters are kept.
    CHECK(extractEnglishWords(QStringLiteral("foo bar baz")) ==
          QStringLiteral("foo bar baz"));

    // Case is preserved.
    CHECK(extractEnglishWords(QStringLiteral("Hello WORLD camelCase")) ==
          QStringLiteral("Hello WORLD camelCase"));

    // Punctuation, numbers and whitespace are separators and are removed.
    CHECK(
        extractEnglishWords(QStringLiteral("hello,world! foo-bar 123 test.")) ==
        QStringLiteral("hello world foo bar test"));
    CHECK(extractEnglishWords(QStringLiteral("multi\nline\ttext here")) ==
          QStringLiteral("multi line text here"));

    // Empty / non-English-only input yields empty output.
    CHECK(extractEnglishWords(QString()).isEmpty());
    CHECK(extractEnglishWords(QString::fromUtf8("中文词语 测试")).isEmpty());
    CHECK(extractEnglishWords(QStringLiteral("123 456 !!!")).isEmpty());
    CHECK(extractEnglishWords(QStringLiteral("a b c 1 2")).isEmpty());
}
