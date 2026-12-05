//! Offline evaluation of captured probe output (DESIGN §6.9).

use crate::manifests::{Reference, TestManifest};
use regex::bytes::{Regex, RegexBuilder};

/// Compile the byte regex dialect shared by manifest validation and verdict evaluation.
pub fn compile(pattern: &str) -> Result<Regex, String> {
    RegexBuilder::new(pattern).build().map_err(|error| error.to_string())
}

/// The captured streams and process status of a reference invocation.
#[derive(Clone, Copy, Debug)]
pub struct Capture<'a> {
    pub stdout: &'a [u8],
    pub stderr: &'a [u8],
    pub exit_code: Option<i32>,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Status {
    Pass,
    Fail,
    Infra,
}

#[derive(Debug, Eq, PartialEq)]
pub struct JudgedLine {
    pub pattern: String,
    pub line: String,
    pub reference_line: Option<String>,
    pub ok: bool,
}

#[derive(Debug, Eq, PartialEq)]
pub struct Verdict {
    pub status: Status,
    pub exit_code: Option<i32>,
    pub exit_line_ok: bool,
    pub judged: Vec<JudgedLine>,
    pub unmatched_patterns: Vec<String>,
}

fn lines(stdout: &[u8]) -> impl Iterator<Item = &[u8]> {
    stdout.split_inclusive(|&byte| byte == b'\n').map(|segment| {
        let line = segment.strip_suffix(b"\n").unwrap_or(segment);
        line.strip_suffix(b"\r").unwrap_or(line)
    })
}

/// Judge a started invocation. A missing exit code means it did not exit normally,
/// including a timeout. The caller reports failure to start as infrastructure failure.
/// Stderr remains evidence and is outside the judged stdout line stream.
pub fn judge(
    manifest: &TestManifest,
    stdout: &[u8],
    exit_code: Option<i32>,
    reference: Option<&Capture<'_>>,
) -> Verdict {
    let stdout: Vec<_> = lines(stdout).collect();
    let expected_exit_ok = exit_code.and_then(|code| u32::try_from(code).ok()) == manifest.expected_exit
        && manifest.expected_exit.is_some();
    let exit_line_ok = manifest.legacy_exit_line == Some(true)
        || manifest.expected_exit.is_some_and(|expected| {
            stdout.iter().rev().find(|line| !line.is_empty()).copied() == Some(format!("EXIT {expected}").as_bytes())
        });
    let mut verdict = Verdict {
        status: Status::Fail,
        exit_code,
        exit_line_ok,
        judged: Vec::new(),
        unmatched_patterns: Vec::new(),
    };
    let Ok(patterns) = manifest
        .judged
        .iter()
        .map(|pattern| compile(pattern))
        .collect::<Result<Vec<_>, _>>()
    else {
        // A manifest constructed without validation can contain an unusable pattern.
        verdict.status = Status::Infra;
        return verdict;
    };

    let reference_required = manifest.reference != Reference::None;
    let reference = reference.filter(|_| reference_required);
    let reference_stdout: Vec<_> = reference
        .into_iter()
        .flat_map(|capture| lines(capture.stdout))
        .collect();
    let mut reference_failed = reference_required && reference.and_then(|capture| capture.exit_code) != Some(0);
    let mut comparisons_ok = true;
    for (pattern, regex) in manifest.judged.iter().zip(patterns) {
        let compare = manifest.compare.contains(pattern);
        let reference_matches: Vec<_> = reference_stdout
            .iter()
            .copied()
            .filter(|line| regex.is_match(line))
            .collect();
        reference_failed |= reference_required && reference_matches.is_empty();
        let mut count = 0;
        for line in stdout.iter().copied().filter(|line| regex.is_match(line)) {
            let reference_line = if compare {
                reference_matches.get(count).copied()
            } else {
                None
            };
            let ok = !compare || reference_line == Some(line);
            comparisons_ok &= ok;
            count += 1;
            // Keep the equality test byte-exact. Render non-UTF-8 lossily for the result's string fields.
            verdict.judged.push(JudgedLine {
                pattern: pattern.clone(),
                line: String::from_utf8_lossy(line).into_owned(),
                reference_line: reference_line.map(|line| String::from_utf8_lossy(line).into_owned()),
                ok,
            });
        }
        if count == 0 {
            verdict.unmatched_patterns.push(pattern.clone());
        }
        comparisons_ok &= !compare || count == reference_matches.len();
    }

    if reference_failed {
        verdict.status = Status::Infra;
    } else if expected_exit_ok && exit_line_ok && verdict.unmatched_patterns.is_empty() && comparisons_ok {
        verdict.status = Status::Pass;
    }
    verdict
}
