#include "ocr_artifact.h"
#include "ocr_stopwords.h"
#include <algorithm>
#include <ranges>
#include <string>
#include <unordered_set>
#include <utf8proc.h>
#include <vector>

namespace zenny::core
{
namespace
{
const std::unordered_set<std::string_view> &rareStartBigrams()
{
    static const std::unordered_set<std::string_view> values = {
        "rr", "nd", "kl", "nk", "nt", "ns", "nc", "nv", "nm", "nl", "nr", "rb",
        "rc", "rd", "rf", "rg", "rj", "rk", "rm", "rp", "rs", "rt", "rv", "rw",
        "rz", "lb", "lc", "ld", "lf", "lg", "lk", "lm", "ln", "lp", "lq", "lr",
        "ls", "lt", "lv", "lw", "mb", "mc", "mf", "mg", "mj", "mk", "ml", "mp",
        "mq", "mr", "ms", "mt", "mv", "mw", "nb", "nf", "nh", "nj", "np", "nq",
        "nr", "nv", "nw", "nx", "nz", "pb", "pd", "pf", "pj", "pk", "pn", "pp",
        "pq", "pt", "pw", "px", "sb", "sd", "sf", "sg", "sj", "ss", "sv", "sw",
        "tb", "tc", "td", "tf", "tg", "tj", "tk", "tl", "tm", "tn", "tp", "tq",
        "ts", "tt", "tv", "tw", "uc", "ue", "ug", "uh", "uj", "uk", "um", "up",
        "uq", "uu", "vb", "vc", "vd", "vf", "vg", "vj", "vk", "vl", "vm", "vn",
        "vp", "vq", "vr", "vs", "vt", "vv", "vw", "wb", "wc", "wd", "wf", "wg",
        "wj", "wk", "wl", "wm", "wn", "wp", "wq", "wr", "ws", "wt", "wv", "ww",
        "xc", "xd", "xf", "xg", "xj", "xk", "xl", "xm", "xn", "xp", "xq", "xr",
        "xs", "xt", "xv", "xw", "zc", "zd", "zf", "zg", "zj", "zk", "zl", "zm",
        "zn", "zp", "zq", "zr", "zs", "zt", "zv", "zw",
    };
    return values;
}

const std::unordered_set<std::string_view> &commonStartTrigrams()
{
    static const std::unordered_set<std::string_view> values = {
        "the", "and", "for", "are", "but", "not", "you", "all", "can", "was",
        "wil", "may", "has", "had", "did", "thi", "tha", "wit", "fro", "hav",
        "bee", "mor", "som", "wor", "rea", "pro", "con", "com", "dis", "pre",
        "sub", "int", "ext", "var", "fun", "obj", "imp", "exp", "res", "ret",
        "def", "pub", "pri", "sta", "str", "sor", "fil", "tex", "dat", "num",
        "col", "row", "tab", "key", "val", "typ", "err", "msg", "log", "deb",
        "inf", "war", "fai", "tes", "ben", "hel", "abo", "add", "rem", "upd",
        "del", "get", "set", "put", "pos", "new", "old", "cur", "bes", "cas",
        "dec", "inc", "out", "ove", "und", "whe", "wha", "how", "why", "sha",
        "cou", "wou", "nee", "see", "kee", "mak", "tak", "giv", "fin", "len",
        "str", "cha", "flo", "boo", "dou", "sho", "byt", "dir", "pat", "nam",
        "siz", "kno", "def", "use", "wor", "lik", "loo", "doe", "let", "any",
        "eve", "man", "bot", "eac", "few", "mos", "oth", "nor", "onl", "sam",
        "ver", "jus", "bec", "asi", "uni", "usi", "wri", "cre", "mov", "cop",
        "ope", "clo", "bef", "aft", "bet", "bel", "dur", "alo", "aga", "fir",
        "las", "nex", "goo", "hig", "low", "big", "sma", "lon", "sho", "til",
        "nei", "ano",
    };
    return values;
}

const std::unordered_set<std::string_view> &keepAbbreviations()
{
    static const std::unordered_set<std::string_view> values = {
        "ASR",   "OCR",  "LLM",   "UI",   "IDE",   "API", "SDK",   "JSON",
        "XML",   "YAML", "TOML",  "INI",  "YML",   "CMD", "EXE",   "DLL",
        "SO",    "ZIP",  "TAR",   "GZ",   "BZ2",   "GIF", "SVG",   "ICO",
        "PNG",   "JPG",  "JPEG",  "CSS",  "HTML",  "MD",  "TXT",   "UTF",
        "CRLF",  "HTTP", "HTTPS", "TCP",  "UDP",   "IP",  "DNS",   "SSL",
        "SSH",   "FTP",  "SFTP",  "SMB",  "WASM",  "CLI", "GUI",   "TUI",
        "RPC",   "REST", "URL",   "URI",  "URN",   "PID", "GID",   "UID",
        "UUID",  "GUID", "SHA",   "AES",  "RSA",   "CPU", "GPU",   "RAM",
        "ROM",   "SSD",  "HDD",   "USB",  "PCI",   "DMA", "BSD",   "MIT",
        "GPL",   "AGPL", "LGPL",  "MSVC", "MINGW", "GCC", "CLANG", "NINJA",
        "CMAKE", "QT",
    };
    return values;
}

bool isLetter(utf8proc_int32_t c)
{
    const auto category = utf8proc_category(c);
    return category >= UTF8PROC_CATEGORY_LU && category <= UTF8PROC_CATEGORY_LO;
}

bool isUpper(utf8proc_int32_t c)
{
    return utf8proc_category(c) == UTF8PROC_CATEGORY_LU;
}

bool isLower(utf8proc_int32_t c)
{
    return utf8proc_category(c) == UTF8PROC_CATEGORY_LL;
}

bool isDigit(utf8proc_int32_t c)
{
    return utf8proc_category(c) == UTF8PROC_CATEGORY_ND;
}
} // namespace

bool looksLikeOcrArtifact(std::string_view token)
{
    std::vector<utf8proc_int32_t> chars;
    std::size_t utf16Size = 0;
    std::string alpha;
    for (std::size_t offset = 0; offset < token.size();) {
        utf8proc_int32_t c = 0;
        const auto size = utf8proc_iterate(
            reinterpret_cast<const utf8proc_uint8_t *>(token.data() + offset),
            static_cast<utf8proc_ssize_t>(token.size() - offset), &c);
        if (size < 0) {
            return true;
        }
        if (isLetter(c)) {
            alpha.append(token.substr(offset, static_cast<std::size_t>(size)));
        }
        chars.push_back(c);
        utf16Size += c > 0xffff ? 2 : 1;
        offset += static_cast<std::size_t>(size);
    }
    if (std::ranges::all_of(chars, isDigit) || utf16Size <= 2) {
        return true;
    }
    const bool ascii =
        std::ranges::all_of(chars, [](auto c) { return c <= 127; });
    if (ascii && std::ranges::any_of(chars, isLetter)) {
        if (chars.size() <= 4 &&
            std::ranges::any_of(chars | std::views::drop(1), isUpper))
        {
            return true;
        }
        if (chars.size() > 4) {
            if (isLower(chars.front()) &&
                std::ranges::any_of(
                    chars | std::views::drop(1) | std::views::take(3), isUpper))
            {
                return true;
            }
            std::size_t leading = 0;
            while (leading < chars.size() && isUpper(chars[leading])) {
                ++leading;
            }
            if (leading >= 3 &&
                !keepAbbreviations().contains(token.substr(0, leading)))
            {
                return true;
            }
            int transitions = 0;
            for (std::size_t i = 1; i < chars.size(); ++i) {
                if (isLetter(chars[i]) && isLetter(chars[i - 1]) &&
                    isUpper(chars[i]) != isUpper(chars[i - 1]))
                {
                    ++transitions;
                }
            }
            if (transitions >= 4) {
                return true;
            }
        }
    }
    if (ascii && std::ranges::any_of(chars | std::views::drop(1), isDigit)) {
        return true;
    }
    const bool lowercaseOnly = std::ranges::all_of(
        chars, [](auto c) { return !isLetter(c) || isLower(c); });
    return lowercaseOnly && alpha.size() >= 3 &&
           rareStartBigrams().contains(std::string_view(alpha).substr(0, 2)) &&
           !commonStartTrigrams().contains(
               std::string_view(alpha).substr(0, 3));
}

bool shouldKeepOcrToken(OcrTokenKind kind, std::string_view token)
{
    if (kind == OcrTokenKind::Version || kind == OcrTokenKind::Cjk) {
        return true;
    }
    if (kind == OcrTokenKind::Path) {
        auto name = token.substr(0, token.find_last_of('.'));
        const auto separator = name.find_last_of("/\\");
        if (separator != std::string_view::npos) {
            name.remove_prefix(separator + 1);
        }
        return !looksLikeOcrArtifact(name);
    }
    if (looksLikeOcrArtifact(token)) {
        return false;
    }
    if (kind == OcrTokenKind::Identifier) {
        return true;
    }
    if (kind != OcrTokenKind::Word || token.empty()) {
        return false;
    }
    // General word tokens are produced by the ASCII alphanumeric pattern.
    if (token.front() >= 'A' && token.front() <= 'Z') {
        return true;
    }
    std::string lower(token);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
    });
    return token.size() >= 5 && !isEnglishOcrStopWord(lower);
}
} // namespace zenny::core
