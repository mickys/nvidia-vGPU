pub mod bc_decode;
pub mod browser_etw;
pub mod browser_module_identity;
pub mod present_operands;
mod replay_json;
pub mod wddm_debug_snapshot;

/// Split decoded text using Python's str.splitlines() boundaries.
fn split_lines(mut text: &str) -> impl Iterator<Item = &str> {
    std::iter::from_fn(move || {
        if text.is_empty() {
            return None;
        }
        let Some((offset, separator)) = text.char_indices().find(|&(_, ch)| {
            matches!(
                ch,
                '\n' | '\r' | '\x0b' | '\x0c' | '\x1c'..='\x1e' | '\u{85}' | '\u{2028}' | '\u{2029}'
            )
        }) else {
            return Some(std::mem::take(&mut text));
        };
        let line = &text[..offset];
        text = &text[offset + separator.len_utf8()..];
        if separator == '\r' {
            text = text.strip_prefix('\n').unwrap_or(text);
        }
        Some(line)
    })
}

#[cfg(test)]
mod tests {
    use super::split_lines;
    use serde::de::DeserializeOwned;

    #[test]
    fn python_line_boundaries() {
        let text = "\na\r\nb\rc\x0bd\x0ce\x1cf\x1dg\x1eh\u{85}i\u{2028}j\u{2029}\n";
        assert!(split_lines(text).eq(["", "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", ""]));
        assert!(split_lines("one\ttwo\x1fthree").eq(["one\ttwo\x1fthree"]));
        assert_eq!(split_lines("").next(), None);
    }

    pub(super) fn recordings<T: DeserializeOwned>(cases: &str) -> impl Iterator<Item = T> {
        cases
            .lines()
            .map(|line| serde_json::from_str(line).expect("recorded case JSON"))
    }

    pub(super) fn replay_named<T: DeserializeOwned>(
        cases: &str,
        name: &str,
        case_name: impl Fn(&T) -> &str,
        mut replay: impl FnMut(T),
    ) {
        let mut matched = false;
        for case in recordings(cases).filter(|case| case_name(case) == name) {
            matched = true;
            replay(case);
        }
        assert!(matched, "recordings missing for {name}");
    }

    macro_rules! named_cases {
        ($replay:ident; $($case:ident),+ $(,)?) => {
            $(
                #[test]
                fn $case() {
                    $replay(stringify!($case));
                }
            )+
        };
    }

    pub(super) use named_cases;
}
