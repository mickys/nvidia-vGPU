use super::GenError;
use std::ffi::OsString;
use std::fmt::Write;

const HEADER: &str = "[VULKAN-ICD-ARGV-UTF8-HEX-V1]\n";

pub(super) fn generate(tokens: &[OsString]) -> Result<Vec<u8>, GenError> {
    let mut output = String::from(HEADER);
    for token in tokens {
        let token = token.to_str().ok_or_else(|| GenError::input("token is not UTF-8"))?;
        write!(output, "{}:", token.len()).expect("formatting into String cannot fail");
        for byte in token.as_bytes() {
            write!(output, "{byte:02x}").expect("formatting into String cannot fail");
        }
        output.push('\n');
    }
    Ok(output.into_bytes())
}

/// Decode a Vulkan ICD argument receipt using the release packager's format.
pub fn read_vulkan_icd_argv(record: &[u8]) -> Result<Vec<String>, GenError> {
    let Some(mut rows) = record
        .strip_prefix(HEADER.as_bytes())
        .filter(|_| record.ends_with(b"\n"))
    else {
        return Err(GenError::input("invalid Vulkan driver flag record header"));
    };
    let mut tokens = Vec::new();
    while let Some(end) = rows.iter().position(|byte| matches!(byte, b'\r' | b'\n')) {
        tokens.push(read_token(&rows[..end])?);
        let delimiter = rows[end];
        rows = &rows[end + 1..];
        if delimiter == b'\r' {
            rows = rows.strip_prefix(b"\n").unwrap_or(rows);
        }
    }
    Ok(tokens)
}

fn read_token(row: &[u8]) -> Result<String, GenError> {
    let invalid = || GenError::input("invalid Vulkan driver flag record");
    let separator = row.iter().position(|&byte| byte == b':').ok_or_else(invalid)?;
    let (length, encoded) = (&row[..separator], &row[separator + 1..]);
    if length.is_empty() || !length.iter().all(u8::is_ascii_digit) || !encoded.len().is_multiple_of(2) {
        return Err(invalid());
    }

    let encoding_error = || GenError::input("invalid Vulkan driver flag record encoding");
    let encoded = std::str::from_utf8(encoded).map_err(|_| encoding_error())?;
    let mut bytes = Vec::new();
    // Python bytes.fromhex accepts ASCII whitespace between complete hex pairs.
    for word in encoded
        .split(|c: char| c.is_ascii_whitespace() || c == '\x0b')
        .filter(|word| !word.is_empty())
    {
        if !word.len().is_multiple_of(2) || !word.bytes().all(|byte| byte.is_ascii_hexdigit()) {
            return Err(encoding_error());
        }
        for index in (0..word.len()).step_by(2) {
            bytes.push(u8::from_str_radix(&word[index..index + 2], 16).map_err(|_| encoding_error())?);
        }
    }
    let token = String::from_utf8(bytes).map_err(|_| encoding_error())?;
    if std::str::from_utf8(length)
        .ok()
        .and_then(|length| length.parse::<usize>().ok())
        != Some(token.len())
    {
        return Err(GenError::input("invalid Vulkan driver flag record length"));
    }
    Ok(token)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde::Deserialize;

    #[derive(Deserialize)]
    struct Case {
        case: String,
        input: String,
        tokens: Option<Vec<String>>,
        error: Option<String>,
    }

    fn recordings() -> Vec<Case> {
        serde_json::from_str(include_str!("../../../../tests/fixtures/gen/vulkan-argv-verifier.json")).unwrap()
    }

    #[test]
    fn replays_legacy_verifier() {
        for case in recordings() {
            let actual = read_vulkan_icd_argv(case.input.as_bytes());
            match (case.tokens, case.error) {
                (Some(tokens), None) => assert_eq!(actual.unwrap(), tokens, "{}", case.case),
                (None, Some(error)) => assert_eq!(actual.unwrap_err().to_string(), error, "{}", case.case),
                _ => panic!("missing legacy result for {}", case.case),
            }
        }
    }

    #[test]
    fn test_round_trip_repeated_whitespace_and_utf8_path() {
        let case = recordings()
            .into_iter()
            .find(|case| case.case == "round_trip_repeated_whitespace_and_utf8_path")
            .unwrap();
        let tokens = case.tokens.unwrap();
        let record = generate(&tokens.iter().map(OsString::from).collect::<Vec<_>>()).unwrap();
        assert_eq!(record, case.input.as_bytes());
        assert_eq!(read_vulkan_icd_argv(&record).unwrap(), tokens);
    }
}
