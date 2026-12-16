//! PP-OCR recognition decoding, ported from the recognizer part of
//! `src/core/ocr_service.cpp`.

use std::path::Path;

/// Loads the character dictionary, one entry per line (CRLF tolerated).
pub fn load_dictionary(path: &Path) -> Result<Vec<String>, String> {
    let text = std::fs::read_to_string(path).map_err(|error| error.to_string())?;
    Ok(text
        .lines()
        .map(|line| line.trim_end_matches('\r').to_owned())
        .collect())
}

/// Greedy CTC decode: per frame take the argmax, collapse repeats and drop
/// blanks (class 0).
///
/// `logits` is `time * classes` row-major. Classes 1..=dictionary.len() map to
/// the dictionary lines; a trailing class maps to a half-width space, matching
/// the PP-OCRv6 character table (blank + lines + space).
pub fn ctc_greedy_decode(
    logits: &[f32],
    time: usize,
    classes: usize,
    dictionary: &[String],
) -> String {
    if classes == 0 || logits.len() < time.saturating_mul(classes) {
        return String::new();
    }
    let mut text = String::new();
    let mut previous = usize::MAX;
    for frame in 0..time {
        let row = &logits[frame * classes..(frame + 1) * classes];
        let mut best = 0;
        let mut best_value = row[0];
        for (index, value) in row.iter().enumerate().skip(1) {
            if *value > best_value {
                best_value = *value;
                best = index;
            }
        }
        if best != 0 && best != previous {
            if let Some(character) = dictionary.get(best - 1) {
                text.push_str(character);
            } else if best + 1 == classes {
                text.push(' ');
            }
        }
        previous = best;
    }
    text
}

#[cfg(test)]
mod tests {
    use super::{ctc_greedy_decode, load_dictionary};

    fn dictionary() -> Vec<String> {
        ["a", "b", "c"].into_iter().map(str::to_owned).collect()
    }

    #[test]
    fn decodes_with_blank_and_repeat_collapsing() {
        // classes: 0=blank, 1=a, 2=b, 3=c, 4=space
        let frames: [[usize; 5]; 7] = [
            [0, 9, 0, 0, 0],
            [0, 9, 0, 0, 0], // repeat of a -> collapsed
            [0, 0, 9, 0, 0], // b
            [9, 0, 0, 0, 0], // blank
            [0, 9, 0, 0, 0], // a again after blank -> emitted
            [0, 0, 0, 5, 0], // c
            [0, 0, 0, 0, 5], // trailing space class
        ];
        let mut logits = Vec::new();
        for frame in frames {
            logits.extend(frame.map(|value| value as f32));
        }
        assert_eq!(ctc_greedy_decode(&logits, 7, 5, &dictionary()), "abac ");
    }

    #[test]
    fn rejects_malformed_input() {
        assert_eq!(ctc_greedy_decode(&[], 1, 0, &dictionary()), "");
        assert_eq!(ctc_greedy_decode(&[1.0, 2.0], 2, 2, &dictionary()), "");
    }

    #[test]
    fn loads_a_dictionary() {
        let dir = tempfile::TempDir::new().unwrap();
        let path = dir.path().join("keys.txt");
        std::fs::write(&path, "a\r\nb\n中\n").unwrap();
        assert_eq!(load_dictionary(&path).unwrap(), ["a", "b", "中"]);
        assert!(load_dictionary(&dir.path().join("missing.txt")).is_err());
    }
}
