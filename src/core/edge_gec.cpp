#include "edge_gec.h"
#include <algorithm>
#include <array>
#include <bit>
#include <iomanip>
#include <sstream>
#include <vector>

// Derived from edge-tts drm.py (MIT), https://github.com/rany2/edge-tts.
namespace zenny::core
{
namespace
{
#include "edge_gec_constants.inc"
using U = std::uint32_t;
using State = std::array<U, 8>;

U sigma0(U v)
{
    return std::rotr(v, 7) ^ std::rotr(v, 18) ^ (v >> 3);
}

U sigma1(U v)
{
    return std::rotr(v, 17) ^ std::rotr(v, 19) ^ (v >> 10);
}

void expand(std::vector<U> &words, int start)
{
    for (int i = start; i < 64; ++i) {
        words.push_back(sigma1(words[i - 2]) + words[i - 7] +
                        sigma0(words[i - 15]) + words[i - 16]);
    }
}

State rounds(State state, const std::vector<U> &w, int start)
{
    auto [a, b, c, d, e, f, g, h] = state;
    for (int i = start; i < 64; ++i) {
        const U constant =
            start == 14 && i == 14 ? 0xC9DC06A7u : sha256_round_constants[i];
        const U t1 = h +
                     (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) +
                     (g ^ (e & (f ^ g))) + constant + w[i];
        const U t2 = (std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22)) +
                     ((a & b) | (c & (a | b)));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    return {a, b, c, d, e, f, g, h};
}

std::array<unsigned char, 32> digest(const std::string &data)
{
    std::vector<U> w(14, 0);
    w.push_back((static_cast<U>(data[0]) << 16) |
                (static_cast<U>(data[1]) << 8) | static_cast<U>(data[2]));
    w.push_back((static_cast<U>(data[3]) << 24) |
                (static_cast<U>(data[4]) << 16) |
                (static_cast<U>(data[5]) << 8) | static_cast<U>(data[6]));
    for (int i = 16; i < 30; ++i) {
        U v = sha256_schedule[i - 16];
        if (i - 2 >= 14) {
            v += sigma1(w[i - 2]) ^ (i == 16 ? 0x000B92C0u : 0u);
        }
        if (i - 7 >= 14) {
            v += w[i - 7];
        }
        if (i - 15 >= 14) {
            v += sigma0(w[i - 15]) ^ (i == 29 ? 0x059C0B80u : 0u);
        }
        w.push_back(v);
    }
    w.push_back(sigma1(w[28]) + w[23] + sigma0(w[15]) + w[14] + 0xC9DC06A7u -
                sha256_round_constants[14]);
    expand(w, 31);
    State start{};
    std::copy(std::begin(sha256_state), std::end(sha256_state), start.begin());
    auto working = rounds(start, w, 14);
    State state{};
    for (int i = 0; i < 8; ++i) {
        state[i] = sha256_initial[i] + working[i];
    }
    std::vector<unsigned char> tail(data.begin() + 7, data.end());
    tail.push_back(0x80);
    const auto total = 57 + data.size();
    while ((tail.size() + 8) % 64 != 0) {
        tail.push_back(0);
    }
    const auto bits = static_cast<std::uint64_t>(total) * 8;
    for (int i = 7; i >= 0; --i) {
        tail.push_back(static_cast<unsigned char>(bits >> (i * 8)));
    }
    for (std::size_t off = 0; off < tail.size(); off += 64) {
        w.clear();
        for (int i = 0; i < 16; ++i) {
            const auto *p = tail.data() + off + i * 4;
            w.push_back((U(p[0]) << 24) | (U(p[1]) << 16) | (U(p[2]) << 8) |
                        U(p[3]));
        }
        expand(w, 16);
        working = rounds(state, w, 0);
        for (int i = 0; i < 8; ++i) {
            state[i] += working[i];
        }
    }
    std::array<unsigned char, 32> result{};
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 4; ++j) {
            result[i * 4 + j] =
                static_cast<unsigned char>(state[i] >> (24 - j * 8));
        }
    }
    return result;
}

U le32(const unsigned char *p)
{
    return U(p[0]) | (U(p[1]) << 8) | (U(p[2]) << 16) | (U(p[3]) << 24);
}

U rol(U x)
{
    return std::rotl(x, 16);
}

std::array<U, 2> cs64(const std::string &data,
                      const std::array<unsigned char, 32> &hash)
{
    U a = le32(hash.data()) | 1, b = le32(hash.data() + 4) | 1;
    U factors[2] = {a * 0x82893933u, b * 0x82893933u};
    std::vector<U> terms, offsets;
    for (int i = 0; i < 14; ++i) {
        terms.push_back(cs_coeff[i][0] * factors[i % 2]);
        offsets.push_back(cs_coeff[i][1]);
    }
    std::vector<unsigned char> bytes{0};
    bytes.insert(bytes.end(), data.begin(), data.end());
    while (bytes.size() % 8) {
        bytes.push_back(0);
    }
    for (std::size_t i = 0; i < bytes.size() / 4; ++i) {
        U word = le32(bytes.data() + 4 * i), term = word * (i % 2 ? b : a);
        U offset = rol(word) * (i % 2 ? 0xC31713DBu : 0xEF0569FBu);
        if (i == 0) {
            term += 0xF2F90B1Au * factors[0];
            offset += 0x0B1A0000u;
        }
        terms.push_back(term);
        offsets.push_back(offset);
    }
    U swapAcc = 0, swapLast = 0, state = 0, acc = 0;
    for (std::size_t i = 0; i < terms.size(); i += 2) {
        U x = terms[i], y = terms[i + 1];
        U q = rol(offsets[i] + x) * 0x76F50F34u;
        swapAcc += rol(q) * 0xC3EFEA97u + q;
        q = rol(offsets[i + 1] + y) * 0x1881CE3Cu;
        swapLast = rol(q) * 0x35BD1EC9u + q;
        swapAcc += swapLast;
        state = state * a + x;
        state = rol(state) * 0xCF98B111u;
        state = rol(state) * 0x87085B9Fu;
        state = rol(state) * 0x12CEB96Du;
        state = rol(state) * 0x257E1D83u;
        acc += state;
        U t = state * b + y;
        t = rol(t) * 0xA27416F5u;
        t = rol(t) * 0xD38396FFu;
        state = rol(rol(t) * 0x7C932B89u) * 0xBFA49F69u;
        acc += state;
    }
    return {swapLast ^ state, swapAcc ^ acc};
}
} // namespace

std::string edgeSecMsGec(std::int64_t unixSeconds)
{
    auto seconds = unixSeconds + 11644473600LL;
    seconds -= seconds % 300;
    const auto data = std::to_string(seconds * 10000000LL) +
                      "6A5AA1D4EAFF4E9FB37E23D68491D6F4";
    const auto hash = digest(data);
    const auto cs = cs64(data, hash);
    std::ostringstream out;
    out << std::hex << std::uppercase << std::setfill('0');
    for (auto v : cs) {
        for (int i = 0; i < 4; ++i) {
            out << std::setw(2) << ((v >> (i * 8)) & 255);
        }
    }
    out << '-';
    for (auto b : hash) {
        out << std::setw(2) << unsigned(b);
    }
    return out.str();
}
} // namespace zenny::core
