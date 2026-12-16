//! Small text helpers.
//!
//! Ported from `src/core/text_filter.cpp` incrementally: this module currently
//! holds the English-word extractor used to keep OCR context useful before the
//! full OCR token pipeline lands.

use std::collections::HashSet;

/// Extracts unique English words of at least three letters, in first-seen
/// order, joined by single spaces.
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
            let key = word.to_ascii_lowercase();
            if seen.insert(key) {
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

#[cfg(test)]
mod tests {
    use super::extract_english_words;

    #[test]
    fn keeps_words_of_three_letters_or_more_once() {
        assert_eq!(
            extract_english_words("Hello, world! This is a test of Rust and hello again"),
            "Hello world This test Rust and again"
        );
    }

    #[test]
    fn ignores_non_ascii_text() {
        assert_eq!(
            extract_english_words("中文 only English terms 中文"),
            "only English terms"
        );
    }
}
