#include "clean_text.h"

#include <catch2/catch_test_macros.hpp>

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
