use super::GenError;
use std::ffi::OsString;
use std::fmt::Write;

pub(super) fn generate(tokens: &[OsString]) -> Result<Vec<u8>, GenError> {
    let mut output = String::from("[VULKAN-ICD-ARGV-UTF8-HEX-V1]\n");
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
