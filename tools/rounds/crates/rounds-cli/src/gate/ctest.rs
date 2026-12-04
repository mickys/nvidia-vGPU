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

fn name(field: &str) -> bool {
    !field.is_empty()
        && field
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'_' | b'-' | b'.'))
}

pub(super) fn parse(output: &[u8]) -> Option<(Counts, Vec<String>)> {
    let mut expected = None;
    let mut suites = BTreeSet::new();
    let mut cases = BTreeMap::new();
    let mut totals = Counts::default();
    let mut failures = Vec::new();
    for line in output.split_inclusive(|byte| *byte == b'\n') {
        if ![b"SUITES".as_slice(), b"SUITE", b"CASE"].iter().any(|tag| {
            line.strip_prefix(*tag)
                .is_some_and(|tail| tail.is_empty() || tail[0].is_ascii_whitespace())
        }) {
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
