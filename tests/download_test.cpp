#include "core/download.h"
#include <filesystem>

int main(int argc, char **argv)
{
    if (argc != 4) {
        return 2;
    }
    const auto result = zenny::core::downloadFile(
        {.url = argv[1], .destination = std::filesystem::u8path(argv[2])});
    const bool expectedSuccess = std::string_view(argv[3]) == "success";
    return bool(result) == expectedSuccess ? 0 : 1;
}
