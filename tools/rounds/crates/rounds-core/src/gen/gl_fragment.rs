use super::GenError;
use std::fmt::Write;

pub(super) fn generate(source: &str) -> Result<Vec<u8>, GenError> {
    let source = source.replace("\r\n", "\n").replace('\r', "\n");
    let section = source
        .find("bool initialize_draw(")
        .and_then(|start| source.get(start..))
        .and_then(|tail| tail.find("        const char source[] =").map(|start| &tail[start..]))
        .and_then(|tail| tail.find("        if (shader) {").map(|end| &tail[..end]))
        .ok_or_else(|| GenError::input("substring not found"))?;

    let mut shader = String::new();
    let mut tail = section;
    while let Some(index) = tail.find(['"', '/']) {
        tail = &tail[index..];
        if tail.starts_with("//") {
            tail = &tail[tail.find('\n').unwrap_or(tail.len())..];
            continue;
        }
        if let Some(comment) = tail.strip_prefix("/*")
            && let Some(end) = comment.find("*/")
        {
            tail = &comment[end + 2..];
            continue;
        }
        if tail.starts_with('"')
            && let Some(end) = string_end(tail)
        {
            let text: String = serde_json::from_str(&tail[..end]).map_err(GenError::input)?;
            shader.push_str(&text);
            tail = &tail[end..];
        } else {
            tail = &tail[1..];
        }
    }

    if !shader.contains("cbuffer Fragment") || !shader.contains("float4 blend_rgba_ps") {
        return Err(GenError::input("Production fragment source was not identified"));
    }
    let quoted = serde_json::to_string(&shader).map_err(GenError::input)?;
    let mut output = String::from("static const char production_gl_shader[] = ");
    for character in quoted.chars() {
        if (' '..='~').contains(&character) {
            output.push(character);
        } else {
            for unit in character.encode_utf16(&mut [0; 2]) {
                write!(output, "\\u{unit:04x}").expect("formatting into String cannot fail");
            }
        }
    }
    output.push_str(";\n");
    Ok(output.into_bytes())
}

fn string_end(tail: &str) -> Option<usize> {
    let mut escaped = false;
    for (index, byte) in tail.bytes().enumerate().skip(1) {
        if byte == b'"' && !escaped {
            return Some(index + 1);
        }
        escaped = byte == b'\\' && !escaped;
    }
    None
}
