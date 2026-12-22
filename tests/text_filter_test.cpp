#include "../src/core/text_filter.h"

#include <cstdio>
#include <exception>
#include <stdexcept>

int main()
{
    const auto require = [](bool value) {
        if (!value) {
            throw std::runtime_error("text filter regression");
        }
    };
    try {
        using zenny::core::excludeContextTerms;

        // Nothing to exclude without an input, and an empty context stays
        // empty.
        require(excludeContextTerms("Zenny API", "") == "Zenny API");
        require(excludeContextTerms("", "Zenny API").empty());

        // Exact matches are removed case-insensitively, the rest is kept in
        // order.
        require(excludeContextTerms("Zenny API server", "i use zenny daily") ==
                "API server");

        // ASCII terms only match on word boundaries.
        require(excludeContextTerms("API", "capital letters") == "API");
        require(excludeContextTerms("API", "the api is ready") == "");
        require(excludeContextTerms("zen", "zenny") == "zen");

        // CJK terms are matched as plain substrings.
        require(excludeContextTerms("语音 输入法 屏幕", "语音输入法") ==
                "屏幕");

        // Paths and identifiers are compared as whole terms.
        require(excludeContextTerms("C:\\tools\\zenny.exe Kestrel",
                                    "run C:\\tools\\zenny.exe now") ==
                "Kestrel");
    }
    catch (const std::exception &error) {
        std::fprintf(stderr, "FAILED: %s\n", error.what());
        return 1;
    }
    return 0;
}
