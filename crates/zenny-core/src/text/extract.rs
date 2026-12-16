//! Token extractors, ported from `src/core/text_filter.cpp`.
//!
//! The C++ code mixes `std::regex` (ECMAScript) with manual byte scans. The
//! Rust regexes spell the ASCII classes out (`[A-Za-z0-9_]` instead of `\w`)
//! so both engines match the same text.

use std::collections::HashSet;
use std::sync::OnceLock;

use fancy_regex::Regex as FancyRegex;
use regex::Regex;
use unicode_normalization::UnicodeNormalization;

use crate::ocr::artifact::{OcrTokenKind, should_keep_ocr_token};
use crate::ocr::stopwords::is_chinese_ocr_stop_word;

/// NFKC normalization (`UTF8PROC_COMPAT | UTF8PROC_COMPOSE` in the C++ code).
pub fn normalize_compatibility(text: &str) -> Result<String, String> {
    Ok(text.nfkc().collect())
}

/// Normalizes OCR text: NFKC, collapsed whitespace, trimmed ends and no space
/// between two CJK characters.
pub fn normalize_ocr_text(text: &str) -> Result<String, String> {
    let normalized = normalize_compatibility(text)?;
    let mut characters: Vec<char> = Vec::with_capacity(normalized.len());
    for character in normalized.chars() {
        if character == ' ' || ('\t'..='\r').contains(&character) {
            if characters.last() != Some(&' ') {
                characters.push(' ');
            }
        } else {
            characters.push(character);
        }
    }
    let mut first = 0;
    while first < characters.len() && characters[first].is_whitespace() {
        first += 1;
    }
    let mut last = characters.len();
    while last > first && characters[last - 1].is_whitespace() {
        last -= 1;
    }
    let mut result = String::with_capacity(normalized.len());
    for index in first..last {
        if characters[index] == ' '
            && index > first
            && index + 1 < last
            && is_cjk(characters[index - 1])
            && is_cjk(characters[index + 1])
        {
            continue;
        }
        result.push(characters[index]);
    }
    Ok(result)
}

fn is_cjk(character: char) -> bool {
    ('\u{4e00}'..='\u{9fff}').contains(&character)
}

/// CJK runs of at least two characters that are not stop words.
pub fn extract_cjk_ocr_tokens(text: &str) -> Vec<String> {
    fn flush(result: &mut Vec<String>, sequence: &mut String, count: &mut usize) {
        if *count >= 2 && !is_chinese_ocr_stop_word(sequence) {
            result.push(sequence.clone());
        }
        sequence.clear();
        *count = 0;
    }

    let mut result = Vec::new();
    let mut sequence = String::new();
    let mut count = 0;
    for character in text.chars() {
        if is_cjk(character) {
            sequence.push(character);
            count += 1;
        } else {
            flush(&mut result, &mut sequence, &mut count);
        }
    }
    flush(&mut result, &mut sequence, &mut count);
    result
}

/// `v1`, `v2.3` style version tokens.
pub fn extract_ocr_versions(text: &str) -> Vec<String> {
    let bytes = text.as_bytes();
    let digit = |character: u8| character.is_ascii_digit();
    let word = |character: u8| {
        digit(character)
            || character.is_ascii_uppercase()
            || character.is_ascii_lowercase()
            || character == b'_'
    };
    let mut result = Vec::new();
    let mut index = 0;
    while index < bytes.len() {
        let starts_version = (bytes[index] == b'v' || bytes[index] == b'V')
            && !(index > 0 && word(bytes[index - 1]));
        if starts_version {
            let mut end = index + 1;
            while end < bytes.len() && digit(bytes[end]) {
                end += 1;
            }
            if end > index + 1 {
                let first_dot = end;
                while end + 1 < bytes.len() && bytes[end] == b'.' && digit(bytes[end + 1]) {
                    end += 2;
                    while end < bytes.len() && digit(bytes[end]) {
                        end += 1;
                    }
                }
                if end != first_dot {
                    result.push(text[index..end].to_owned());
                    index = end;
                    continue;
                }
            }
        }
        index += 1;
    }
    result
}

fn ocr_extensions() -> &'static str {
    r"\.(?:cmake|json|jpeg|dylib|html|yaml|toml|scss|cpp|hpp|cxx|hxx|java|qrc|pro|txt|yml|ini|cfg|conf|png|jpg|gif|svg|ico|xml|css|less|exe|dll|lib|zip|tar|bz2|bat|ps1|cmd|cc|hh|py|rs|js|ts|go|ui|md|so|gz|7z|sh|h|c|a)(?![A-Za-z0-9_])"
}

fn ascii_space() -> &'static str {
    r"[ \t\n\r\x0b\x0c]"
}

fn ocr_paths() -> &'static FancyRegex {
    static PATTERN: OnceLock<FancyRegex> = OnceLock::new();
    PATTERN.get_or_init(|| {
        FancyRegex::new(&format!(
            r#"(?:^|[ \t\n\r\x0b\x0c,;:()\[\]{{}}<>"'\x60]|，|。)(?:[A-Za-z0-9_.~\-]+[\\/])?[A-Za-z0-9_.~\-]{{3,}}{}"#,
            ocr_extensions()
        ))
        .expect("valid OCR path pattern")
    })
}

/// File paths with known extensions.
pub fn extract_ocr_paths(text: &str) -> Vec<String> {
    if text.is_empty() {
        return Vec::new();
    }
    ocr_paths()
        .find_iter(text)
        .filter_map(Result::ok)
        .filter_map(|matched| {
            let matched = matched.as_str();
            let start = matched.char_indices().find(|(_, character)| {
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.~-_\\/"
                    .contains(*character)
            })?;
            Some(matched[start.0..].to_owned())
        })
        .collect()
}

fn broken_identifiers() -> &'static FancyRegex {
    static PATTERN: OnceLock<FancyRegex> = OnceLock::new();
    PATTERN.get_or_init(|| {
        FancyRegex::new(&format!(
            r"[A-Za-z0-9_\-~]+_[A-Za-z0-9_\-~]*{}[A-Za-z0-9_\-~]*_[A-Za-z0-9_\-~]{{2,}}(?:{})?",
            ascii_space(),
            ocr_extensions()
        ))
        .expect("valid broken identifier pattern")
    })
}

/// Identifiers broken by OCR into two pieces separated by whitespace.
pub fn extract_broken_ocr_identifiers(text: &str) -> Vec<String> {
    if text.is_empty() {
        return Vec::new();
    }
    broken_identifiers()
        .find_iter(text)
        .filter_map(Result::ok)
        .filter_map(|matched| {
            let matched = matched.as_str();
            let joined = matched.replace(' ', "");
            (joined.len() != matched.len()).then_some(joined)
        })
        .collect()
}

fn identifiers() -> &'static Regex {
    static PATTERN: OnceLock<Regex> = OnceLock::new();
    PATTERN.get_or_init(|| {
        Regex::new(r"[A-Z][a-z]+(?:[A-Z][a-z]*)+|[a-z]+_[a-z][A-Za-z0-9_]*|[a-z]+[A-Z][a-zA-Z]*")
            .expect("valid identifier pattern")
    })
}

/// camelCase, PascalCase and snake_case identifiers of at least 4 bytes.
pub fn extract_ocr_identifiers(text: &str) -> Vec<String> {
    if text.is_empty() {
        return Vec::new();
    }
    identifiers()
        .find_iter(text)
        .filter(|matched| matched.as_str().len() >= 4)
        .map(|matched| matched.as_str().to_owned())
        .collect()
}

/// Runs of letters and digits of at least five characters that start with a
/// letter and are not glued to another word character.
pub fn extract_ocr_alphanumeric_words(text: &str) -> Vec<String> {
    let bytes = text.as_bytes();
    let letter = |character: u8| character.is_ascii_alphabetic();
    let digit = |character: u8| character.is_ascii_digit();
    let word = |character: u8| letter(character) || digit(character) || character == b'_';
    let mut result = Vec::new();
    let mut index = 0;
    while index < bytes.len() {
        if !letter(bytes[index]) || (index > 0 && word(bytes[index - 1])) {
            index += 1;
            continue;
        }
        let start = index;
        index += 1;
        while index < bytes.len() && (letter(bytes[index]) || digit(bytes[index])) {
            index += 1;
        }
        if index - start >= 5 && (index == bytes.len() || !word(bytes[index])) {
            result.push(text[start..index].to_owned());
        }
    }
    result
}

/// Unique English words of at least three letters, in first-seen order.
pub fn extract_english_words(text: &str) -> String {
    let mut output = String::new();
    let mut seen = HashSet::new();
    let bytes = text.as_bytes();
    let mut begin = 0;
    while begin < bytes.len() {
        while begin < bytes.len() && !bytes[begin].is_ascii_alphabetic() {
            begin += 1;
        }
        let mut end = begin;
        while end < bytes.len() && bytes[end].is_ascii_alphabetic() {
            end += 1;
        }
        if end - begin >= 3 {
            let word = &text[begin..end];
            if seen.insert(word.to_ascii_lowercase()) {
                if !output.is_empty() {
                    output.push(' ');
                }
                output.push_str(word);
            }
        }
        begin = end;
    }
    output
}

/// Combines the extractors into deduplicated terminology, the C++
/// `extractOcrWords`.
pub fn extract_ocr_words(text: &str) -> Result<String, String> {
    let normalized = normalize_ocr_text(text)?;
    let mut seen: HashSet<String> = HashSet::new();
    let mut result = String::new();
    let mut append = |kind: OcrTokenKind, tokens: Vec<String>| {
        for token in tokens {
            if !should_keep_ocr_token(kind, &token) {
                continue;
            }
            if seen.insert(token.to_lowercase()) {
                if !result.is_empty() {
                    result.push(' ');
                }
                result.push_str(&token);
            }
        }
    };
    append(OcrTokenKind::Path, extract_ocr_paths(&normalized));
    append(
        OcrTokenKind::Identifier,
        extract_broken_ocr_identifiers(&normalized),
    );
    append(
        OcrTokenKind::Identifier,
        extract_ocr_identifiers(&normalized),
    );
    append(OcrTokenKind::Version, extract_ocr_versions(&normalized));
    append(
        OcrTokenKind::Word,
        extract_ocr_alphanumeric_words(&normalized),
    );
    append(OcrTokenKind::Cjk, extract_cjk_ocr_tokens(&normalized));
    Ok(result)
}

/// Applies `(pattern, replacement)` rules in order.
///
/// Replacement syntax is the Rust `regex` one (`$1`, `${name}`, `$0`); the C++
/// ECMAScript form `$&` is not supported.
pub fn apply_regex_replacements(text: &str, rules: &[(String, String)]) -> Result<String, String> {
    if text.is_empty() || rules.is_empty() {
        return Ok(text.to_owned());
    }
    let mut output = text.to_owned();
    for (pattern, replacement) in rules {
        if pattern.is_empty() {
            continue;
        }
        let regex =
            Regex::new(pattern).map_err(|error| format!("invalid regex '{pattern}': {error}"))?;
        output = regex
            .replace_all(&output, replacement.as_str())
            .into_owned();
    }
    Ok(output)
}

#[cfg(test)]
mod tests {
    use super::{
        apply_regex_replacements, extract_cjk_ocr_tokens, extract_english_words,
        extract_ocr_identifiers, extract_ocr_paths, extract_ocr_versions, extract_ocr_words,
        normalize_ocr_text,
    };

    #[test]
    fn normalizes_fullwidth_and_cjk_spacing() {
        assert_eq!(normalize_ocr_text("ＡＢＣ  测试").unwrap(), "ABC 测试");
        assert_eq!(normalize_ocr_text("中 文").unwrap(), "中文");
        assert_eq!(
            normalize_ocr_text("  hello\tworld \n").unwrap(),
            "hello world"
        );
    }

    #[test]
    fn extracts_versions_and_identifiers() {
        assert_eq!(extract_ocr_versions("v1.2.3 and v4"), vec!["v1.2.3"]);
        assert!(
            extract_ocr_identifiers("use ConfigStore and getValue")
                .contains(&"ConfigStore".to_owned())
        );
        assert!(
            extract_ocr_paths("see src/config_store.cpp now")
                .contains(&"src/config_store.cpp".to_owned())
        );
    }

    #[test]
    fn extracts_cjk_runs_without_stop_words() {
        let tokens = extract_cjk_ocr_tokens("语音识别，文件");
        assert_eq!(tokens, vec!["语音识别"]);
    }

    #[test]
    fn combines_and_deduplicates_terminology() {
        let words = extract_ocr_words("Zenny uses ConfigStore in src/main.rs. zenny").unwrap();
        assert!(words.contains("ConfigStore"));
        assert!(words.contains("src/main.rs"));
        assert_eq!(words.matches("Zenny").count(), 1);
    }

    #[test]
    fn applies_regex_rules_in_order() {
        let rules = vec![
            ("foo".to_owned(), "bar".to_owned()),
            ("bar(\\d)".to_owned(), "baz$1".to_owned()),
        ];
        assert_eq!(apply_regex_replacements("foo1", &rules).unwrap(), "baz1");
        assert!(apply_regex_replacements("x", &[("(".to_owned(), String::new())]).is_err());
    }

    #[test]
    fn keeps_unique_english_words() {
        assert_eq!(
            extract_english_words("Hello, world! This is a test of Rust and hello again"),
            "Hello world This test Rust and again"
        );
    }
}
