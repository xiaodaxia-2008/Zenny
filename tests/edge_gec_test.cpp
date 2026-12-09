#include "core/edge_gec.h"
#include <iostream>

int main()
{
    const auto actual = zenny::core::edgeSecMsGec(1700000000);
    const std::string expected =
        "2CD23A2CA0B2595A-"
        "F3C846C370E05F9CC83ACC5F995C5F5D87A4D0F14CE8936A0F902E64099E38A2";
    if (actual != expected) {
        std::cerr << actual << '\n';
        return 1;
    }
    if (zenny::core::edgeSecMsGec(0) !=
        "52BC7A17B50DFEC9-"
        "28C4394775C8751CD2F6859C030C06DB1489ACAB3B3A7651831FC26895177ED6")
    {
        return 1;
    }
    if (zenny::core::edgeSecMsGec(2000000000) !=
        "2D62557F1142BC5D-"
        "FD9C30C68FF194A5EE6B45FEFC5E2BA1D1239F88A90569AB55CFFFAA7799F40E")
    {
        return 1;
    }
    return 0;
}
