use serde::Serialize;
use std::collections::{BTreeMap, BTreeSet};

#[derive(Default, Debug, Eq, PartialEq, Serialize)]
pub(super) struct Counts {
    pub total: u64,
    pub passed: u64,
    pub failed: u64,
}

fn number(field: &str, prefix: &str) -> Option<u64> {
    let digits = field.strip_prefix(prefix)?;
    (!digits.is_empty() && digits.bytes().all(|byte| byte.is_ascii_digit()))
        .then(|| digits.parse().ok())
        .flatten()
}

pub(super) fn name(field: &str) -> bool {
    !field.is_empty()
        && field
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'_' | b'-' | b'.'))
}

fn protocol_line(line: &[u8], tag: &[u8]) -> bool {
    line.strip_prefix(tag)
        .is_some_and(|tail| tail.is_empty() || tail[0].is_ascii_whitespace())
}

pub(super) fn has_banner(output: &[u8]) -> bool {
    output
        .split(|&byte| byte == b'\n')
        .any(|line| protocol_line(line, b"SUITES"))
}

pub(super) fn case_result(output: &[u8], wanted_suite: &str, wanted_case: &str) -> Result<bool, &'static str> {
    let mut banner = false;
    let mut result = None;
    let mut block = Vec::new();
    for line in output.split_inclusive(|&byte| byte == b'\n') {
        if protocol_line(line, b"SUITES") {
            let count = std::str::from_utf8(line)
                .ok()
                .and_then(|line| line.strip_prefix("SUITES "))
                .and_then(|count| count.strip_suffix('\n'))
                .and_then(|count| number(count, ""));
            if banner || !count.is_some_and(|count| count > 0) {
                return Err("protocol-invalid");
            }
            banner = true;
        } else if banner && protocol_line(line, b"CASE") {
            block.extend_from_slice(line);
        } else if banner && protocol_line(line, b"SUITE") {
            let fields = String::from_utf8_lossy(line);
            if fields.split_ascii_whitespace().nth(1) == Some(wanted_suite) {
                if result.is_some() {
                    return Err("protocol-invalid");
                }
                let hits = block
                    .split(|&byte| byte == b'\n')
                    .filter(|line| {
                        line.split(|byte| byte.is_ascii_whitespace())
                            .filter(|field| !field.is_empty())
                            .nth(1)
                            == Some(wanted_case.as_bytes())
                    })
                    .count();
                let mut selected = b"SUITES 1\n".to_vec();
                selected.extend_from_slice(&block);
                selected.extend_from_slice(line);
                result = Some(match hits {
                    0 => parse(&selected).ok_or("protocol-invalid").and(Err("case-missing")),
                    1 => parse(&selected)
                        .ok_or("protocol-invalid")
                        .map(|(_, failures)| failures.contains(&format!("c-tests::{wanted_suite}::{wanted_case}"))),
                    _ => Err("case-duplicate"),
                });
            }
            block.clear();
        }
    }
    result.unwrap_or(Err("suite-missing"))
}

pub(super) fn parse(output: &[u8]) -> Option<(Counts, Vec<String>)> {
    let mut expected = None;
    let mut suites = BTreeSet::new();
    let mut cases = BTreeMap::new();
    let mut totals = Counts::default();
    let mut failures = Vec::new();
    for line in output.split_inclusive(|byte| *byte == b'\n') {
        if ![b"SUITES".as_slice(), b"SUITE", b"CASE"]
            .iter()
            .any(|tag| protocol_line(line, tag))
        {
            continue;
        }
        let line = std::str::from_utf8(line.strip_suffix(b"\n")?).ok()?;
        let fields = line.split_ascii_whitespace().collect::<Vec<_>>();
        match fields.as_slice() {
            ["SUITES", count] if expected.is_none() => expected = Some(number(count, "")?),
            ["CASE", case, verdict @ ..] if expected.is_some() && name(case) => {
                let failed = match verdict {
                    ["PASS"] => false,
                    ["FAIL", _, ..] => true,
                    _ => return None,
                };
                if cases.insert(*case, failed).is_some() {
                    return None;
                }
            }
            ["SUITE", suite, total, passed, failed] if expected.is_some() && name(suite) => {
                let total = number(total, "total=")?;
                let passed = number(passed, "passed=")?;
                let failed = number(failed, "failed=")?;
                if !suites.insert(*suite)
                    || total != passed.checked_add(failed)?
                    || total != cases.len() as u64
                    || failed != cases.values().filter(|&&value| value).count() as u64
                {
                    return None;
                }
                totals.total = totals.total.checked_add(total)?;
                totals.passed = totals.passed.checked_add(passed)?;
                totals.failed = totals.failed.checked_add(failed)?;
                failures.extend(
                    cases
                        .iter()
                        .filter(|(_, failed)| **failed)
                        .map(|(case, _)| format!("c-tests::{suite}::{case}")),
                );
                cases.clear();
            }
            _ => return None,
        }
    }
    (!suites.is_empty() && expected == Some(suites.len() as u64) && cases.is_empty()).then_some((totals, failures))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sums_binaries_and_qualifies_failures() {
        let output = b"make: entering\nSUITES 2\nCASE same PASS\nSUITE test_a total=1 passed=1 failed=0\nCASE same FAIL bad value\nSUITE test_b total=1 passed=0 failed=1\n";
        let (counts, failed) = parse(output).unwrap();
        assert_eq!(
            counts,
            Counts {
                total: 2,
                passed: 1,
                failed: 1
            }
        );
        assert_eq!(failed, ["c-tests::test_b::same"]);
    }

    #[test]
    fn selected_case_rejects_duplicate_footers_and_zero_suites() {
        let duplicate =
            b"SUITES 2\nCASE x PASS\nSUITE test_a total=1 passed=1 failed=0\nSUITE test_a total=0 passed=0 failed=0\n";
        for output in [duplicate.as_slice(), b"SUITES 0\n"] {
            assert_eq!(case_result(output, "test_a", "x"), Err("protocol-invalid"));
        }
    }

    #[test]
    fn rejects_truncated_result_line() {
        let output = b"SUITES 1\nCASE x PASS\nSUITE test_a total=1 passed=1 failed=0";
        assert!(parse(output).is_none());
    }

    #[test]
    fn rejects_missing_or_inconsistent_results() {
        for output in [
            "SUITES 0\n",
            "SUITES 1\nCASE x PASS\n",
            "SUITES 2\nSUITE test_a total=0 passed=0 failed=0\nSUITE test_a total=0 passed=0 failed=0\n",
            "SUITES 1\nCASE x FAIL problem\nSUITE test_a total=1 passed=1 failed=0\n",
            "SUITES 1\nCASE x PASS\nCASE x PASS\nSUITE test_a total=2 passed=2 failed=0\n",
        ] {
            assert!(parse(output.as_bytes()).is_none(), "{output}");
        }
    }
}
