#include "../src/core/ocr_service.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        std::cerr << "Usage: ZennyPpOcrV6Example IMAGE [MODEL_DIRECTORY]\n";
        return 1;
    }
    try {
        const std::filesystem::path modelDir =
            argc == 3 ? std::filesystem::u8path(argv[2])
                      : std::filesystem::u8path(ZENNY_PPOCRV6_MODEL_DIR);
        std::ifstream image(std::filesystem::u8path(argv[1]), std::ios::binary);
        if (!image) {
            throw std::runtime_error("cannot open image");
        }
        const std::vector<std::uint8_t> bytes{
            std::istreambuf_iterator<char>(image),
            std::istreambuf_iterator<char>()};
        zenny::core::PpOcrService service(modelDir);
        const auto result = service.recognize(bytes);
        std::cout << result.text << '\n';
        return 0;
    }
    catch (const std::exception &error) {
        std::cerr << "OCR failed: " << error.what() << '\n';
        return 1;
    }
}
