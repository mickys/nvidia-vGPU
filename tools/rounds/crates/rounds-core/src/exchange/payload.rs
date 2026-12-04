use super::{Exchange, stdin_digest};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::collections::BTreeMap;
use std::io;

const BASE64: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

#[derive(Debug, Deserialize, PartialEq, Eq, Serialize)]
pub struct Payload {
    #[serde(rename = "in")]
    pub location: String,
    pub field: String,
    pub sha256: String,
    pub size: usize,
}

impl Payload {
    fn reference(&self) -> String {
        format!("@payload:{}:{}", self.sha256, self.size)
    }
}

pub(crate) fn decode(text: &str) -> io::Result<Vec<u8>> {
    fn value(byte: u8) -> Option<u8> {
        Some(match byte {
            b'A'..=b'Z' => byte - b'A',
            b'a'..=b'z' => byte - b'a' + 26,
            b'0'..=b'9' => byte - b'0' + 52,
            b'+' => 62,
            b'/' => 63,
            _ => return None,
        })
    }
    let invalid = || io::Error::other("invalid QGA base64 payload");
    let (chunks, rest) = text.as_bytes().as_chunks::<4>();
    if !rest.is_empty() {
        return Err(invalid());
    }
    let mut decoded = Vec::with_capacity(chunks.len() * 3);
    for (index, &[a, b, c, d]) in chunks.iter().enumerate() {
        let a = value(a).ok_or_else(invalid)?;
        let b = value(b).ok_or_else(invalid)?;
        decoded.push(a << 2 | b >> 4);
        let last = index + 1 == chunks.len();
        if last && c == b'=' && d == b'=' && b & 15 == 0 {
            break;
        }
        let c = value(c).ok_or_else(invalid)?;
        decoded.push(b << 4 | c >> 2);
        if last && d == b'=' && c & 3 == 0 {
            break;
        }
        let d = value(d).ok_or_else(invalid)?;
        decoded.push(c << 6 | d);
    }
    Ok(decoded)
}

pub(crate) fn encode(bytes: &[u8]) -> String {
    let mut text = String::new();
    for chunk in bytes.chunks(3) {
        let a = chunk[0];
        let b = chunk.get(1).copied().unwrap_or_default();
        let c = chunk.get(2).copied().unwrap_or_default();
        let digit = |n: u8| char::from(BASE64[usize::from(n)]);
        text.push(digit(a >> 2));
        text.push(digit((a & 3) << 4 | b >> 4));
        text.push(if chunk.len() > 1 {
            digit((b & 15) << 2 | c >> 6)
        } else {
            '='
        });
        text.push(if chunk.len() > 2 { digit(c & 63) } else { '=' });
    }
    text
}

fn request(argv: &[String]) -> Option<(usize, Value)> {
    if argv.first()?.as_str() != "virsh" {
        return None;
    }
    let command = argv.iter().position(|arg| arg == "qemu-agent-command")?;
    argv.iter().enumerate().skip(command + 1).find_map(|(index, arg)| {
        let request: Value = serde_json::from_str(arg).ok()?;
        request.get("execute").is_some().then_some((index, request))
    })
}

fn payload(text: &str, value: &Value, location: &str, parent: &str) -> io::Result<(Payload, Vec<u8>, String)> {
    let old = value[parent]["buf-b64"]
        .as_str()
        .ok_or_else(|| io::Error::other("missing QGA buf-b64"))?;
    let bytes = decode(old)?;
    let payload = Payload {
        location: location.into(),
        field: format!("{parent}.buf-b64"),
        sha256: stdin_digest(&bytes),
        size: bytes.len(),
    };
    let rewritten = replace_field(text, old, &payload.reference())?;
    Ok((payload, bytes, rewritten))
}

// Keep the surrounding argv and output byte-exact. QGA exchanges here contain one buf-b64 field.
fn replace_field(text: &str, old: &str, new: &str) -> io::Result<String> {
    let mut strings = text.match_indices(['"', '\\']);
    let mut value_start = None;
    let mut range = None;
    while let Some((start, delimiter)) = strings.next() {
        if delimiter != "\"" {
            return Err(io::Error::other("invalid QGA JSON delimiter"));
        }
        let mut end = None;
        while let Some((index, delimiter)) = strings.next() {
            if delimiter == "\\" {
                // A backslash escapes the immediately following byte, not the next delimiter.
                if strings.clone().next().is_some_and(|(next, _)| next == index + 1) {
                    strings.next();
                }
            } else {
                end = Some(index + 1);
                break;
            }
        }
        let end = end.ok_or_else(|| io::Error::other("unterminated QGA JSON string"))?;
        let literal = &text[start..end];
        if value_start == Some(start) {
            if serde_json::from_str::<String>(literal)? == old && range.replace(start..end).is_some() {
                return Err(io::Error::other("ambiguous QGA buf-b64 field"));
            }
            value_start = None;
        } else if literal == r#""buf-b64""# {
            let suffix = text[end..].trim_start();
            if let Some(value) = suffix.strip_prefix(':') {
                value_start = Some(text.len() - value.trim_start().len());
            }
        }
    }
    let range = range.ok_or_else(|| io::Error::other("QGA buf-b64 field not found"))?;
    let mut rewritten = text.to_owned();
    rewritten.replace_range(range, &serde_json::to_string(new)?);
    Ok(rewritten)
}

#[cfg(unix)]
pub(crate) fn rewrite_push(
    exchange: &mut Exchange,
    store: impl FnOnce(&str, &[u8]) -> io::Result<()>,
) -> io::Result<()> {
    if let Some((index, request)) = request(&exchange.argv)
        && request["execute"].as_str() == Some("guest-file-write")
    {
        let (payload, bytes, rewritten) = payload(&exchange.argv[index], &request, "argv", "arguments")?;
        store(&payload.sha256, &bytes)?;
        exchange.argv[index] = rewritten;
        exchange.payloads.push(payload);
    }
    Ok(())
}

#[cfg(unix)]
pub(crate) fn rewrite_pull(
    exchange: &mut Exchange,
    store: impl FnOnce(&str, &[u8]) -> io::Result<()>,
) -> io::Result<()> {
    if exchange.exit == Some(0)
        && request(&exchange.argv).is_some_and(|(_, request)| request["execute"].as_str() == Some("guest-file-read"))
    {
        let stdout = exchange.stdout.as_deref().unwrap_or_default();
        let reply: Value = serde_json::from_str(stdout)?;
        if reply.get("return").is_some() {
            let (payload, bytes, rewritten) = payload(stdout, &reply, "stdout", "return")?;
            store(&payload.sha256, &bytes)?;
            exchange.stdout = Some(rewritten);
            exchange.payloads.push(payload);
        }
    }
    Ok(())
}

pub(super) fn matches_argv(next: &Exchange, argv: &[String]) -> io::Result<bool> {
    let Some(expected) = next.payloads.iter().find(|payload| payload.location == "argv") else {
        return Ok(next.argv == argv);
    };
    let Some((index, request)) = request(argv) else {
        return Ok(false);
    };
    let (actual, _, rewritten) = payload(&argv[index], &request, "argv", "arguments")?;
    let mut argv = argv.to_vec();
    argv[index] = rewritten;
    Ok(&actual == expected && next.argv == argv)
}

pub(super) fn replay_stdout(next: &Exchange, supplied: &BTreeMap<String, Vec<u8>>) -> io::Result<Option<String>> {
    let Some(payload) = next.payloads.iter().find(|payload| payload.location == "stdout") else {
        return Ok(next.stdout.clone());
    };
    let bytes = supplied
        .get(&payload.sha256)
        .filter(|bytes| bytes.len() == payload.size)
        .ok_or_else(|| io::Error::other(format!("payload not supplied: {}", payload.sha256)))?;
    let stdout = next.stdout.as_deref().unwrap_or_default();
    let reply: Value = serde_json::from_str(stdout)?;
    let reference = payload.reference();
    if payload.field != "return.buf-b64" || reply["return"]["buf-b64"].as_str() != Some(&reference) {
        return Err(io::Error::other("invalid QGA payload reference"));
    }
    Ok(Some(replace_field(stdout, &reference, &encode(bytes))?))
}
