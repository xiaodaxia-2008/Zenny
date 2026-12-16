//! OCR artifact filtering, ported from `src/core/ocr_artifact.cpp`.
//!
//! Decides whether a token extracted from screen OCR looks like a recognition
//! artifact (garbage) or a word worth keeping as terminology context.

use std::collections::HashSet;
use std::sync::LazyLock;

use super::stopwords::is_english_ocr_stop_word;

/// Kinds of tokens produced by the OCR extractors.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OcrTokenKind {
    Path,
    Identifier,
    Version,
    Word,
    Cjk,
}

static RARE_START_BIGRAMS: LazyLock<HashSet<&'static str>> = LazyLock::new(|| {
    [
        "rr", "nd", "kl", "nk", "nt", "ns", "nc", "nv", "nm", "nl", "nr", "rb", "rc", "rd", "rf",
        "rg", "rj", "rk", "rm", "rp", "rs", "rt", "rv", "rw", "rz", "lb", "lc", "ld", "lf", "lg",
        "lk", "lm", "ln", "lp", "lq", "lr", "ls", "lt", "lv", "lw", "mb", "mc", "mf", "mg", "mj",
        "mk", "ml", "mp", "mq", "mr", "ms", "mt", "mv", "mw", "nb", "nf", "nh", "nj", "np", "nq",
        "nr", "nv", "nw", "nx", "nz", "pb", "pd", "pf", "pj", "pk", "pn", "pp", "pq", "pt", "pw",
        "px", "sb", "sd", "sf", "sg", "sj", "ss", "sv", "sw", "tb", "tc", "td", "tf", "tg", "tj",
        "tk", "tl", "tm", "tn", "tp", "tq", "ts", "tt", "tv", "tw", "uc", "ue", "ug", "uh", "uj",
        "uk", "um", "up", "uq", "uu", "vb", "vc", "vd", "vf", "vg", "vj", "vk", "vl", "vm", "vn",
        "vp", "vq", "vr", "vs", "vt", "vv", "vw", "wb", "wc", "wd", "wf", "wg", "wj", "wk", "wl",
        "wm", "wn", "wp", "wq", "wr", "ws", "wt", "wv", "ww", "xc", "xd", "xf", "xg", "xj", "xk",
        "xl", "xm", "xn", "xp", "xq", "xr", "xs", "xt", "xv", "xw", "zc", "zd", "zf", "zg", "zj",
        "zk", "zl", "zm", "zn", "zp", "zq", "zr", "zs", "zt", "zv", "zw",
    ]
    .into_iter()
    .collect()
});

static COMMON_START_TRIGRAMS: LazyLock<HashSet<&'static str>> = LazyLock::new(|| {
    [
        "the", "and", "for", "are", "but", "not", "you", "all", "can", "was", "wil", "may", "has",
        "had", "did", "thi", "tha", "wit", "fro", "hav", "bee", "mor", "som", "wor", "rea", "pro",
        "con", "com", "dis", "pre", "sub", "int", "ext", "var", "fun", "obj", "imp", "exp", "res",
        "ret", "def", "pub", "pri", "sta", "str", "sor", "fil", "tex", "dat", "num", "col", "row",
        "tab", "key", "val", "typ", "err", "msg", "log", "deb", "inf", "war", "fai", "tes", "ben",
        "hel", "abo", "add", "rem", "upd", "del", "get", "set", "put", "pos", "new", "old", "cur",
        "bes", "cas", "dec", "inc", "out", "ove", "und", "whe", "wha", "how", "why", "sha", "cou",
        "wou", "nee", "see", "kee", "mak", "tak", "giv", "fin", "len", "cha", "flo", "boo", "dou",
        "sho", "byt", "dir", "pat", "nam", "siz", "kno", "use", "lik", "loo", "doe", "let", "any",
        "eve", "man", "bot", "eac", "few", "mos", "oth", "nor", "onl", "sam", "ver", "jus", "bec",
        "asi", "uni", "usi", "wri", "cre", "mov", "cop", "ope", "clo", "bef", "aft", "bet", "bel",
        "dur", "alo", "aga", "fir", "las", "nex", "goo", "hig", "low", "big", "sma", "lon", "til",
        "nei", "ano",
    ]
    .into_iter()
    .collect()
});

static KEEP_ABBREVIATIONS: LazyLock<HashSet<&'static str>> = LazyLock::new(|| {
    [
        "ASR", "OCR", "LLM", "UI", "IDE", "API", "SDK", "JSON", "XML", "YAML", "TOML", "INI",
        "YML", "CMD", "EXE", "DLL", "SO", "ZIP", "TAR", "GZ", "BZ2", "GIF", "SVG", "ICO", "PNG",
        "JPG", "JPEG", "CSS", "HTML", "MD", "TXT", "UTF", "CRLF", "HTTP", "HTTPS", "TCP", "UDP",
        "IP", "DNS", "SSL", "SSH", "FTP", "SFTP", "SMB", "WASM", "CLI", "GUI", "TUI", "RPC",
        "REST", "URL", "URI", "URN", "PID", "GID", "UID", "UUID", "GUID", "SHA", "AES", "RSA",
        "CPU", "GPU", "RAM", "ROM", "SSD", "HDD", "USB", "PCI", "DMA", "BSD", "MIT", "GPL", "AGPL",
        "LGPL", "MSVC", "MINGW", "GCC", "CLANG", "NINJA", "CMAKE", "QT",
    ]
    .into_iter()
    .collect()
});

fn is_letter(character: char) -> bool {
    character.is_alphabetic()
}

fn is_upper(character: char) -> bool {
    character.is_uppercase()
}

fn is_lower(character: char) -> bool {
    character.is_lowercase()
}

fn is_digit(character: char) -> bool {
    character.is_ascii_digit()
}

/// Whether an OCR token looks like a recognition artifact.
pub fn looks_like_ocr_artifact(token: &str) -> bool {
    let chars: Vec<char> = token.chars().collect();
    let utf16_size: usize = chars.iter().map(|character| character.len_utf16()).sum();
    let alpha: String = chars.iter().copied().filter(|c| is_letter(*c)).collect();
    if chars.iter().all(|character| is_digit(*character)) || utf16_size <= 2 {
        return true;
    }
    let ascii = chars.iter().all(|character| *character as u32 <= 127);
    if ascii && chars.iter().any(|character| is_letter(*character)) {
        if chars.len() <= 4 && chars.iter().skip(1).any(|character| is_upper(*character)) {
            return true;
        }
        if chars.len() > 4 {
            if is_lower(chars[0]) && chars.iter().skip(1).take(3).any(|c| is_upper(*c)) {
                return true;
            }
            let mut leading = 0;
            while leading < chars.len() && is_upper(chars[leading]) {
                leading += 1;
            }
            if leading >= 3 {
                let prefix: String = chars[..leading].iter().collect();
                if !KEEP_ABBREVIATIONS.contains(prefix.as_str()) {
                    return true;
                }
            }
            let transitions = chars
                .windows(2)
                .filter(|pair| {
                    is_letter(pair[0])
                        && is_letter(pair[1])
                        && is_upper(pair[0]) != is_upper(pair[1])
                })
                .count();
            if transitions >= 4 {
                return true;
            }
        }
    }
    if ascii && chars.iter().skip(1).any(|character| is_digit(*character)) {
        return true;
    }
    let lowercase_only = chars
        .iter()
        .all(|character| !is_letter(*character) || is_lower(*character));
    lowercase_only && alpha.len() >= 3 && {
        let bigram: String = alpha.chars().take(2).collect();
        let trigram: String = alpha.chars().take(3).collect();
        RARE_START_BIGRAMS.contains(bigram.as_str())
            && !COMMON_START_TRIGRAMS.contains(trigram.as_str())
    }
}

/// Whether a token of `kind` should be kept as context terminology.
pub fn should_keep_ocr_token(kind: OcrTokenKind, token: &str) -> bool {
    if kind == OcrTokenKind::Version || kind == OcrTokenKind::Cjk {
        return true;
    }
    if kind == OcrTokenKind::Path {
        let mut name = token.rsplit_once('.').map_or(token, |(name, _)| name);
        if let Some((_, last)) = name.rsplit_once(['/', '\\']) {
            name = last;
        }
        return !looks_like_ocr_artifact(name);
    }
    if looks_like_ocr_artifact(token) {
        return false;
    }
    if kind == OcrTokenKind::Identifier {
        return true;
    }
    if kind != OcrTokenKind::Word || token.is_empty() {
        return false;
    }
    // General word tokens are produced by the ASCII alphanumeric pattern.
    if token.starts_with(|c: char| c.is_ascii_uppercase()) {
        return true;
    }
    let lower = token.to_lowercase();
    token.len() >= 5 && !is_english_ocr_stop_word(&lower)
}

#[cfg(test)]
mod tests {
    use super::{OcrTokenKind, looks_like_ocr_artifact, should_keep_ocr_token};

    #[test]
    fn filters_artifacts() {
        assert!(looks_like_ocr_artifact("ab"));
        assert!(looks_like_ocr_artifact("1234"));
        assert!(!looks_like_ocr_artifact("siliconflow"));
        assert!(!looks_like_ocr_artifact("Zenny"));
    }

    #[test]
    fn keeps_abbreviations_and_versions() {
        assert!(!looks_like_ocr_artifact("HTTPS"));
        assert!(should_keep_ocr_token(OcrTokenKind::Version, "v1.2.3"));
        assert!(should_keep_ocr_token(OcrTokenKind::Cjk, "语音识别"));
        assert!(!should_keep_ocr_token(OcrTokenKind::Word, "the"));
        assert!(should_keep_ocr_token(OcrTokenKind::Word, "Zenny"));
    }
}
