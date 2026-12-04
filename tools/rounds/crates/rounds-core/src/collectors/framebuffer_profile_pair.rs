//! Offline validation of the Fn51 and Fn80 framebuffer receipts.
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    Size,
    Attempt,
    RpcHeader,
    RpcResult,
    TimeOrder,
    SuccessStatus,
    PayloadWindow,
    Underflow,
    Fn51Digest,
    Fn80Digest,
    BootChanged,
    DriverDigest,
    DriverIdentity,
    InvalidWindow,
    OutsideWindow,
}

#[derive(Debug, Deserialize)]
pub struct Scope {
    pub boot_id_before: String,
    pub boot_id_after: String,
    pub boot_time_100ns: u64,
    pub start_floor_100ns: u64,
    pub capture_end_100ns: u64,
    pub expected_sys_sha256: String,
    pub loaded_sys_sha256: String,
    pub loaded_sys_path: String,
    pub selected_oem_inf: String,
    pub device_problem_code: i64,
    pub fn51_sha256: String,
    pub fn80_sha256: String,
}

#[derive(Debug, Serialize, PartialEq, Eq)]
pub struct Spans {
    pub fn51_lower: u64,
    pub fn51_upper: u64,
    pub fn51_span: u64,
    pub fn80_tax: u64,
    pub fn80_length: u64,
    pub fn80_usable: u64,
    pub spans_equal: bool,
}

#[derive(Debug, Serialize, PartialEq, Eq)]
pub struct Output {
    pub start_attempt: u32,
    pub fn51_time_100ns: u64,
    pub fn80_time_100ns: u64,
    pub fn80_status: u32,
    pub fn80_transport_poisoned: bool,
    pub paired: bool,
    #[serde(flatten, skip_serializing_if = "Option::is_none")]
    pub spans: Option<Spans>,
}

fn read<const N: usize>(data: &[u8], offset: usize) -> Result<[u8; N], Error> {
    data.get(offset..)
        .and_then(|tail| tail.get(..N))
        .and_then(|word| word.try_into().ok())
        .ok_or(Error::Size)
}

fn u32_at(data: &[u8], offset: usize) -> Result<u32, Error> {
    Ok(u32::from_le_bytes(read(data, offset)?))
}

fn u64_at(data: &[u8], offset: usize) -> Result<u64, Error> {
    Ok(u64::from_le_bytes(read(data, offset)?))
}

fn header(data: &[u8], function: u32, length: u32, sequence: u32) -> Result<(), Error> {
    for (offset, expected) in [(0, 0x03000000), (4, 0x43505256), (8, length), (12, function)] {
        if u32_at(data, offset)? != expected {
            return Err(Error::RpcHeader);
        }
    }
    if u32_at(data, 16)? != 0 || !matches!(u32_at(data, 20)?, 0 | u32::MAX) || u32_at(data, 24)? != sequence {
        return Err(Error::RpcResult);
    }
    Ok(())
}

pub fn validate(fn51: &[u8], fn80: &[u8]) -> Result<Output, Error> {
    if fn51.len() != 840 || fn80.len() != 80 {
        return Err(Error::Size);
    }
    let start_attempt = u32_at(fn51, 4)?;
    if u32_at(fn51, 0)? != 2 || u32_at(fn80, 0)? != 1 || start_attempt == 0 || start_attempt != u32_at(fn80, 4)? {
        return Err(Error::Attempt);
    }
    header(&fn51[16..48], 51, 0xf80, 5)?;
    let mut output = Output {
        start_attempt,
        fn51_time_100ns: u64_at(fn51, 8)?,
        fn80_time_100ns: u64_at(fn80, 8)?,
        fn80_status: u32_at(fn80, 16)?,
        fn80_transport_poisoned: u32_at(fn80, 20)? != 0,
        paired: false,
        spans: None,
    };
    if output.fn80_time_100ns < output.fn51_time_100ns {
        return Err(Error::TimeOrder);
    }
    if output.fn80_transport_poisoned || output.fn80_status & 0x80000000 != 0 {
        return Ok(output);
    }
    if output.fn80_status != 0 {
        return Err(Error::SuccessStatus);
    }
    header(&fn80[24..56], 80, 0x38, 0x80000005)?;
    if (u32_at(fn80, 56)?, u32_at(fn80, 60)?) != (0x1458, 0x10) {
        return Err(Error::PayloadWindow);
    }
    let fn51_lower = u64_at(fn51, 48)?;
    let fn51_upper = u64_at(fn51, 56)?;
    let fn80_tax = u64_at(fn80, 64)?;
    let fn80_length = u64_at(fn80, 72)?;
    let fn51_span = fn51_upper.checked_sub(fn51_lower).ok_or(Error::Underflow)?;
    let fn80_usable = fn80_length.checked_sub(fn80_tax).ok_or(Error::Underflow)?;
    output.paired = true;
    output.spans = Some(Spans {
        fn51_lower,
        fn51_upper,
        fn51_span,
        fn80_tax,
        fn80_length,
        fn80_usable,
        spans_equal: fn51_span == fn80_usable,
    });
    Ok(output)
}

/// Check internal consistency against an independently supplied capture scope.
pub fn validate_capture(fn51: &[u8], fn80: &[u8], scope: &Scope) -> Result<Output, Error> {
    for (bytes, hash, error) in [
        (fn51, &scope.fn51_sha256, Error::Fn51Digest),
        (fn80, &scope.fn80_sha256, Error::Fn80Digest),
    ] {
        if !hash.eq_ignore_ascii_case(&format!("{:x}", Sha256::digest(bytes))) {
            return Err(error);
        }
    }
    if scope.boot_id_before.is_empty() || scope.boot_id_before != scope.boot_id_after {
        return Err(Error::BootChanged);
    }
    if scope.expected_sys_sha256.len() != 64
        || !scope.expected_sys_sha256.bytes().all(|b| b.is_ascii_hexdigit())
        || !scope.expected_sys_sha256.eq_ignore_ascii_case(&scope.loaded_sys_sha256)
    {
        return Err(Error::DriverDigest);
    }
    if scope.loaded_sys_path.is_empty() || scope.selected_oem_inf.is_empty() {
        return Err(Error::DriverIdentity);
    }
    let output = validate(fn51, fn80)?;
    if [scope.boot_time_100ns, scope.start_floor_100ns, scope.capture_end_100ns].contains(&0) {
        return Err(Error::InvalidWindow);
    }
    if output.fn51_time_100ns < scope.boot_time_100ns.max(scope.start_floor_100ns)
        || output.fn80_time_100ns > scope.capture_end_100ns
    {
        return Err(Error::OutsideWindow);
    }
    Ok(output)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::collectors::tests::{named_cases, replay_named};
    use serde_json::Value;

    #[derive(Deserialize)]
    struct Case {
        name: String,
        a: String,
        b: String,
        scope: Option<Scope>,
        result: Option<Value>,
        error: Option<String>,
    }

    fn decode(hex: &str) -> Vec<u8> {
        (0..hex.len())
            .step_by(2)
            .map(|i| u8::from_str_radix(&hex[i..i + 2], 16).unwrap())
            .collect()
    }

    fn replay(name: &str) {
        replay_named(
            include_str!("../../../../tests/fixtures/collectors/framebuffer_profile_pair/cases.jsonl"),
            name,
            |case: &Case| &case.name,
            |case| {
                let (a, b) = (decode(&case.a), decode(&case.b));
                let actual = match case.scope {
                    Some(scope) => validate_capture(&a, &b, &scope),
                    None => validate(&a, &b),
                };
                if let Some(expected) = case.result {
                    assert_eq!(serde_json::to_value(actual.unwrap()).unwrap(), expected);
                } else {
                    let expected = match case.error.as_deref().unwrap() {
                        "capture version or Start attempt mismatch" => Error::Attempt,
                        "RPC result, private result, or sequence mismatch" => Error::RpcResult,
                        "unsigned coordinate subtraction underflow" => Error::Underflow,
                        "reply outside the observed boot and Start window" => Error::OutsideWindow,
                        error => panic!("unexpected recorded error {error}"),
                    };
                    assert_eq!(actual, Err(expected));
                }
            },
        );
    }
    named_cases!(replay; test_matched_and_mismatched_span, test_attempt_sequence_and_underflow,
        test_boot_scope_rejects_stale_fn51_even_with_matching_attempt, test_failure_and_poison_are_unpaired);
}
