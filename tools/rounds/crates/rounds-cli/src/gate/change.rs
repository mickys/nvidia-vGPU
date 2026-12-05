use super::{ctest, error, infra, read_log, suite};
use rounds_core::job::StepOutcome;
use rounds_core::work::{Error, git};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::BTreeSet;
use std::fs::{self, File};
use std::io;
use std::ops::ControlFlow;
use std::path::Path;
use std::process::Command;

#[derive(Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Declaration {
    schema: u32,
    card: u32,
    pub(super) gated: bool,
    new_tests: Vec<String>,
    test_paths: Vec<String>,
    #[serde(default, rename = "mutant")]
    mutants: Vec<Mutant>,
}

#[derive(Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Mutant {
    name: String,
    patch: String,
    test: String,
}

fn path_parts(path: &str) -> bool {
    !path.contains(['\\', ':'])
        && !path.bytes().any(|byte| byte.is_ascii_control())
        && path.split('/').all(|part| !matches!(part, "" | "." | ".." | ".git"))
}

fn case_id(id: &str) -> bool {
    let parts: Vec<_> = id.split("::").collect();
    matches!(&parts[..], ["c-tests", suite, case] if ctest::name(suite) && ctest::name(case))
}

impl Declaration {
    pub fn load(mirror: &Path, tree: &str, card: u32) -> Result<Option<Result<Self, String>>, Error> {
        let path = format!("changes/{card}/change.toml");
        if git(mirror, ["--literal-pathspecs", "ls-tree", tree, "--", &path])?.is_empty() {
            return Ok(None);
        }
        let bytes = match blob(mirror, tree, &path) {
            Ok(bytes) => bytes,
            Err(err) if err.code == 2 => return Ok(Some(Err(err.reason))),
            Err(err) => return Err(err),
        };
        Ok(Some(Self::parse(&bytes, card).map_err(|err| format!("{path}: {err}"))))
    }

    fn parse(bytes: &[u8], card: u32) -> io::Result<Self> {
        let text = std::str::from_utf8(bytes).map_err(io::Error::other)?;
        let value: Self = toml::from_str(text).map_err(io::Error::other)?;
        if value.schema != 1 || value.card != card {
            return Err(io::Error::other("invalid declaration schema or card"));
        }
        let mut cases = BTreeSet::new();
        for case in &value.new_tests {
            if !case_id(case) || !cases.insert(case) {
                return Err(io::Error::other(format!(
                    "invalid or duplicate new_tests case {case:?}"
                )));
            }
        }
        for path in &value.test_paths {
            if !path_parts(path) {
                return Err(io::Error::other(format!("invalid test path {path:?}")));
            }
        }
        let mut names = BTreeSet::new();
        for mutant in &value.mutants {
            if mutant.name.trim().is_empty()
                // Leave room for "mutant-" and ".log" in a 255-byte path component.
                || mutant.name.len() > 244
                || mutant.name.contains(['/', '\\'])
                || mutant.name.chars().any(char::is_control)
                || !names.insert(&mutant.name)
            {
                return Err(io::Error::other(format!(
                    "invalid or duplicate mutant name {:?}",
                    mutant.name
                )));
            }
            if !case_id(&mutant.test) || !path_parts(&mutant.patch) {
                return Err(io::Error::other(format!(
                    "invalid test or patch for mutant {:?}",
                    mutant.name
                )));
            }
        }
        Ok(value)
    }

    pub fn has_cases(&self, name: &str) -> bool {
        match name {
            "fails-on-base" => !self.new_tests.is_empty(),
            "mutants" => !self.mutants.is_empty(),
            _ => false,
        }
    }
}

fn regular_blob(mirror: &Path, tree: &str, path: &str) -> Result<(), Error> {
    let entry = git(mirror, ["--literal-pathspecs", "ls-tree", tree, "--", path])?;
    if !entry.starts_with(b"100644 blob ") && !entry.starts_with(b"100755 blob ") {
        return Err(error(2, format!("expected regular file {path} in candidate tree")));
    }
    Ok(())
}

fn blob(mirror: &Path, tree: &str, path: &str) -> Result<Vec<u8>, Error> {
    regular_blob(mirror, tree, path)?;
    git(mirror, ["cat-file", "blob", &format!("{tree}:{path}")])
}

#[derive(Clone, Deserialize, Serialize)]
pub(super) enum Trial {
    Base { candidate: String, paths: Vec<String> },
    Mutant { path: String },
}

impl Trial {
    pub fn apply(&self, work: &suite::Work, git: Command, stdout: &File, stderr: &File) -> io::Result<bool> {
        match self {
            Self::Base { candidate, paths } => {
                let patch = work.suite_dir.join("overlay.patch");
                overlay(&mut suite::tree_git(work), &work.tree, candidate, paths, &patch)?;
                if fs::metadata(&patch)?.len() != 0 && !apply(git, &patch, stdout, stderr)? {
                    return Err(io::Error::other("could not apply base test overlay"));
                }
                Ok(true)
            }
            Self::Mutant { path } => {
                let bytes = match blob(&work.mirror, &work.tree, path) {
                    Ok(bytes) => bytes,
                    Err(err) if err.code == 2 => {
                        std::io::Write::write_all(&mut &*stderr, format!("{}\n", err.reason).as_bytes())?;
                        return Ok(false);
                    }
                    Err(err) => return Err(io::Error::other(err.reason)),
                };
                let patch = work.suite_dir.join("mutant.patch");
                fs::write(&patch, bytes)?;
                apply(git, &patch, stdout, stderr)
            }
        }
    }
}

pub(super) const PATCH_REJECTED: u8 = 2;

fn pathspec(path: &str) -> String {
    if path.contains(['*', '?', '[']) {
        format!(":(top,glob){path}")
    } else {
        format!(":(top,literal){path}")
    }
}

fn overlay(git: &mut Command, base: &str, candidate: &str, paths: &[String], patch: &Path) -> io::Result<()> {
    let output = File::create(patch)?;
    if paths.is_empty() {
        return Ok(());
    }
    let status = git
        .args([
            "diff",
            "--no-ext-diff",
            "--no-textconv",
            "--no-renames",
            "--src-prefix=a/",
            "--dst-prefix=b/",
            "--binary",
            base,
            candidate,
            "--",
        ])
        .args(paths.iter().map(|path| pathspec(path)))
        .stdout(output)
        .status()?;
    if !status.success() {
        return Err(io::Error::other("could not create base test overlay"));
    }
    Ok(())
}

fn apply(mut git: Command, patch: &Path, stdout: &File, stderr: &File) -> io::Result<bool> {
    let status = git
        .args(["apply", "--whitespace=nowarn", "--"])
        .arg(patch)
        .stdout(stdout.try_clone()?)
        .stderr(stderr.try_clone()?)
        .status()?;
    match status.code() {
        Some(code) => Ok(code == 0),
        None => Err(io::Error::other(format!("git apply terminated abnormally: {status}"))),
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum Verdict {
    Pass,
    Fail,
    BuildFailure,
    NoResult(&'static str),
}

fn verdict(case: &str, success: bool, output: &[u8]) -> Verdict {
    if !ctest::has_banner(output) {
        return if success {
            Verdict::NoResult("protocol-invalid")
        } else {
            Verdict::BuildFailure
        };
    }
    let (_, case) = case.split_once("::").unwrap();
    let (suite, case) = case.split_once("::").unwrap();
    match ctest::case_result(output, suite, case) {
        Ok(true) => Verdict::Fail,
        Ok(false) => Verdict::Pass,
        Err(reason) => Verdict::NoResult(reason),
    }
}

impl Verdict {
    fn status(self) -> &'static str {
        match self {
            Self::Pass => "pass",
            Self::Fail => "fail",
            Self::BuildFailure => "fail-build",
            Self::NoResult(_) => "no-result",
        }
    }

    fn detail(self) -> Option<&'static str> {
        match self {
            Self::NoResult(reason) => Some(reason),
            _ => None,
        }
    }
}

fn base_row(case: &str, result: Verdict) -> (Value, bool) {
    let accepted = matches!(result, Verdict::Fail | Verdict::BuildFailure);
    (
        json!({"case": case, "status_on_base": result.status(), "accepted": accepted, "detail": result.detail()}),
        accepted,
    )
}

fn mutant_row(mutant: &Mutant, result: Option<Verdict>) -> (Value, bool) {
    let caught = result == Some(Verdict::Fail);
    (
        json!({"name": mutant.name, "test": mutant.test, "applied": result.is_some(), "caught": caught,
            "test_status": result.map(Verdict::status), "detail": result.and_then(Verdict::detail)}),
        caught,
    )
}

pub(super) struct Report {
    pub rows: Vec<Value>,
    pub failed_cases: Vec<String>,
    pub log: Vec<u8>,
    pub status: &'static str,
}

impl Report {
    pub fn verdicts(&self) -> Value {
        if self.status == "infra" {
            Value::Null
        } else {
            json!(self.rows)
        }
    }

    fn record(&mut self, case: &str, trial: &str, row: (Value, bool)) {
        let (row, accepted) = row;
        self.log.extend_from_slice(format!("{trial}: {row}\n").as_bytes());
        if !accepted {
            self.status = "fail";
            if !self.failed_cases.iter().any(|id| id == case) {
                self.failed_cases.push(case.into());
            }
        }
        self.rows.push(row);
    }
}

pub(super) enum TrialError {
    AdmissionInterrupted(Error),
    Worker(Error),
}

impl TrialError {
    pub(super) fn from_admission(error: io::Error) -> Self {
        if error.kind() == io::ErrorKind::Interrupted {
            Self::AdmissionInterrupted(infra(error))
        } else {
            Self::Worker(infra(error))
        }
    }
}

impl From<Error> for TrialError {
    fn from(error: Error) -> Self {
        Self::Worker(error)
    }
}

pub(super) fn evaluate(
    work: &suite::Work,
    c_tests: Option<&suite::Suite>,
    base: &str,
    declaration: &Declaration,
    mut run: impl FnMut(&suite::Work, &str) -> Result<StepOutcome, TrialError>,
) -> Result<Report, Error> {
    let mut report = Report {
        rows: vec![],
        failed_cases: vec![],
        log: vec![],
        status: "pass",
    };
    let on_base = work.suite.name == "fails-on-base";
    if on_base && !declaration.new_tests.is_empty() {
        let mut trial = prepare(work, c_tests, "base").map_err(infra)?;
        trial.tree = base.into();
        trial.trial = Some(Trial::Base {
            candidate: work.tree.clone(),
            paths: declaration.test_paths.clone(),
        });
        let ControlFlow::Continue(result) = report.trial_result(&trial, &mut run)? else {
            return Ok(report);
        };
        for case in &declaration.new_tests {
            report.record(
                case,
                "base",
                base_row(
                    case,
                    result
                        .verdict(case)
                        .ok_or_else(|| infra("base trial rejected its overlay"))?,
                ),
            );
        }
    } else if !on_base {
        for mutant in &declaration.mutants {
            let name = format!("mutant-{}", mutant.name);
            let path = format!("changes/{}/{}", declaration.card, mutant.patch);
            let mut trial = prepare(work, c_tests, &name).map_err(infra)?;
            trial.trial = Some(Trial::Mutant { path });
            let ControlFlow::Continue(result) = report.trial_result(&trial, &mut run)? else {
                return Ok(report);
            };
            let result = result.verdict(&mutant.test);
            if let Some(Verdict::Pass) = result {
                eprintln!("uncaught mutant {}", mutant.name);
            }
            report.record(&mutant.test, &name, mutant_row(mutant, result));
        }
    }
    Ok(report)
}

fn prepare(work: &suite::Work, c_tests: Option<&suite::Suite>, name: &str) -> io::Result<suite::Work> {
    let mut trial = work.clone();
    trial.suite = c_tests
        .ok_or_else(|| io::Error::other("missing c-tests gate entry"))?
        .clone();
    trial.suite_dir = work.suite_dir.join(name);
    fs::create_dir_all(&trial.suite_dir)?;
    Ok(trial)
}

enum TrialResult {
    Make(bool, Vec<u8>),
    Timeout,
    PatchRejected,
}

impl TrialResult {
    fn verdict(&self, case: &str) -> Option<Verdict> {
        Some(match self {
            Self::Make(success, output) => verdict(case, *success, output),
            Self::Timeout => Verdict::NoResult("timeout"),
            Self::PatchRejected => return None,
        })
    }
}

#[derive(Debug)]
enum TrialStop {
    Step(StepOutcome),
    Worker(String),
}

impl Report {
    fn trial_result(
        &mut self,
        trial: &suite::Work,
        run: &mut impl FnMut(&suite::Work, &str) -> Result<StepOutcome, TrialError>,
    ) -> Result<ControlFlow<TrialStop, TrialResult>, Error> {
        let name = trial.suite_dir.file_name().unwrap().to_str().unwrap();
        let stop = match run(trial, name) {
            Ok(StepOutcome::Exited(exit)) if matches!(exit.code(), Some(0 | 1)) => {
                return Ok(ControlFlow::Continue(TrialResult::Make(
                    exit.success(),
                    read_log(&trial.suite_dir.join("stdout"))?,
                )));
            }
            Ok(StepOutcome::Exited(exit)) if exit.code() == Some(i32::from(PATCH_REJECTED)) => {
                return Ok(ControlFlow::Continue(TrialResult::PatchRejected));
            }
            Ok(StepOutcome::Timeout) => return Ok(ControlFlow::Continue(TrialResult::Timeout)),
            Ok(outcome) => TrialStop::Step(outcome),
            Err(TrialError::AdmissionInterrupted(error)) => return Err(error),
            Err(TrialError::Worker(error)) => TrialStop::Worker(error.reason),
        };
        self.status = "infra";
        let reason = match &stop {
            TrialStop::Step(StepOutcome::Exited(exit)) => format!("worker infrastructure failure: {exit}"),
            TrialStop::Step(outcome) => format!("{outcome:?}"),
            TrialStop::Worker(reason) => reason.clone(),
        };
        self.log.extend_from_slice(format!("{name}: {reason}\n").as_bytes());
        Ok(ControlFlow::Break(stop))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;
    use std::os::unix::process::ExitStatusExt;
    use std::path::PathBuf;
    use std::process::ExitStatus;
    use std::sync::atomic::{AtomicUsize, Ordering};

    static NEXT_FIXTURE: AtomicUsize = AtomicUsize::new(0);

    const CASE: &str = "c-tests::test_fixture::selected";
    const DECLARATION: &str = r#"
schema = 1
card = 455
gated = true
new_tests = ["c-tests::test_fixture::selected"]
test_paths = ["windrivers2/tests/**"]

[[mutant]]
name = "drop-check"
test = "c-tests::test_fixture::selected"
patch = "mutants/drop-check.patch"
"#;

    #[test]
    fn validates_change_schema_and_paths() {
        Declaration::parse(DECLARATION.as_bytes(), 455).unwrap();
        for (original, invalid) in [
            ("schema = 1", "schema = 2"),
            ("card = 455", "card = 454"),
            ("gated = true", "gated = true\nunknown = 1"),
            (CASE, "python-tests::test_fixture::selected"),
            ("windrivers2/tests/**", "../tests/**"),
            ("mutants/drop-check.patch", "mutants/../drop-check.patch"),
        ] {
            let input = DECLARATION.replace(original, invalid);
            assert!(Declaration::parse(input.as_bytes(), 455).is_err(), "{input}");
        }
        let duplicate = format!(
            "{DECLARATION}[[mutant]]{}",
            DECLARATION.split_once("[[mutant]]").unwrap().1
        );
        assert!(Declaration::parse(duplicate.as_bytes(), 455).is_err());
    }

    #[test]
    fn rejects_invalid_mutant_case_with_valid_base_case() {
        let input = DECLARATION.replace(
            &format!("test = \"{CASE}\""),
            "test = \"python-tests::test_fixture::selected\"",
        );
        let err = Declaration::parse(input.as_bytes(), 455).err().unwrap();
        assert!(err.to_string().contains("invalid test or patch for mutant"));
    }

    #[test]
    fn mutant_name_must_fit_the_evidence_filename() {
        let name = "é".repeat(122);
        let input = DECLARATION.replace("name = \"drop-check\"", &format!("name = \"{name}\""));
        assert!(Declaration::parse(input.as_bytes(), 455).is_ok());
        let long = input.replace(&name, &format!("{name}a"));
        let err = Declaration::parse(long.as_bytes(), 455).err().unwrap();
        assert!(err.to_string().contains("invalid or duplicate mutant name"));
    }

    #[test]
    fn base_infra_exit_is_not_a_make_result() {
        let (_fixture, mut work, base, declaration) = Fixture::new("base-infra", "new", "old");
        work.suite = suite::Suite::builtin("fails-on-base");
        let report = evaluate(&work, Some(&c_tests()), &base, &declaration, |trial, name| {
            assert_eq!(name, "base");
            assert_eq!(trial.suite.timeout_s, 1);
            assert_eq!(trial.suite.make_goals().collect::<Vec<_>>(), ["fixture-c"]);
            Ok(StepOutcome::Exited(ExitStatus::from_raw(4 << 8)))
        })
        .unwrap();
        assert_eq!(report.status, "infra");
        assert_eq!(report.verdicts(), Value::Null);
        assert!(report.rows.is_empty());
    }

    #[test]
    fn records_mixed_mutant_results_including_build_failure() {
        let (_fixture, mut work, base, mut declaration) = Fixture::new("mixed", "new", "old");
        work.suite = suite::Suite::builtin("mutants");
        declaration.mutants = ["build", "caught", "survives", "rejected"]
            .map(|name| Mutant {
                name: name.into(),
                patch: "fixture.patch".into(),
                test: CASE.into(),
            })
            .into();
        let report = evaluate(&work, Some(&c_tests()), &base, &declaration, |trial, name| {
            let code = match name {
                "mutant-build" => 1,
                "mutant-caught" => {
                    fs::write(
                        trial.suite_dir.join("stdout"),
                        b"SUITES 1\nCASE selected FAIL fixture\nSUITE test_fixture total=1 passed=0 failed=1\n",
                    )
                    .unwrap();
                    1
                }
                "mutant-survives" => {
                    fs::write(
                        trial.suite_dir.join("stdout"),
                        b"SUITES 1\nCASE selected PASS\nSUITE test_fixture total=1 passed=1 failed=0\n",
                    )
                    .unwrap();
                    0
                }
                "mutant-rejected" => i32::from(PATCH_REJECTED),
                _ => panic!("unexpected trial {name}"),
            };
            Ok(StepOutcome::Exited(ExitStatus::from_raw(code << 8)))
        })
        .unwrap();
        assert_eq!(report.status, "fail");
        assert_eq!(
            report.verdicts(),
            json!([
                {"name":"build","test":CASE,"applied":true,"caught":false,"test_status":"fail-build","detail":null},
                {"name":"caught","test":CASE,"applied":true,"caught":true,"test_status":"fail","detail":null},
                {"name":"survives","test":CASE,"applied":true,"caught":false,"test_status":"pass","detail":null},
                {"name":"rejected","test":CASE,"applied":false,"caught":false,"test_status":null,"detail":null},
            ])
        );
    }

    #[test]
    fn stops_mutants_after_disk_limit() {
        assert_terminal_mutant_stop(
            Ok(StepOutcome::DiskLimit {
                bytes: 42,
                free_bytes: 0,
            }),
            "DiskLimit { bytes: 42, free_bytes: 0 }",
        );
    }

    #[test]
    fn stops_mutants_after_worker_error() {
        assert_terminal_mutant_stop(Err(infra("could not run worker")), "could not run worker");
    }

    fn assert_terminal_mutant_stop(outcome: Result<StepOutcome, Error>, reason: &str) {
        let (_fixture, mut work, base, mut declaration) = Fixture::new("terminal", "new", "old");
        work.suite = suite::Suite::builtin("mutants");
        declaration.mutants = ["rejected", "interrupted", "later"]
            .map(|name| Mutant {
                name: name.into(),
                patch: "fixture.patch".into(),
                test: CASE.into(),
            })
            .into();
        let mut outcome = Some(outcome);
        let report = evaluate(&work, Some(&c_tests()), &base, &declaration, |trial, name| {
            match name {
                "mutant-rejected" => Ok(StepOutcome::Exited(ExitStatus::from_raw(
                    i32::from(PATCH_REJECTED) << 8,
                ))),
                "mutant-interrupted" => {
                    // Simulate interruption while the worker is loading the patch, before make.
                    fs::write(trial.suite_dir.join("stderr"), b"loading patch\n").unwrap();
                    outcome.take().unwrap().map_err(Into::into)
                }
                _ => panic!("a new trial was started after {reason}"),
            }
        })
        .unwrap();
        assert_eq!(report.status, "infra");
        assert_eq!(report.verdicts(), Value::Null);
        let log = String::from_utf8(report.log).unwrap();
        assert!(log.contains("mutant-rejected: "));
        assert!(log.contains(&format!("mutant-interrupted: {reason}")));
    }

    fn trial_gate_fixture(timeout: u64, first_trial: Option<&str>) -> (Fixture, super::super::State, PathBuf) {
        use std::os::unix::fs::PermissionsExt;

        let (fixture, work, _, _) = Fixture::new("mixed-gate", "new", "old");
        let root = &fixture.0;
        let source = root.join("src");
        let declaration = DECLARATION.to_owned()
            + r#"
[[mutant]]
name = "later"
test = "c-tests::test_fixture::selected"
patch = "mutants/later.patch"
"#;
        fs::write(source.join("changes/455/change.toml"), declaration).unwrap();
        Fixture::commit(&source);
        let mirror = root.join("tmp/mirror/vgpu-drivers.git");
        fs::create_dir(mirror.parent().unwrap()).unwrap();
        git(&source, ["clone", "--bare", ".", mirror.to_str().unwrap()]).unwrap();
        fs::write(root.join("tmp/test-admission-cpu"), "5\n").unwrap();

        let installed = root.join("installed");
        fs::create_dir_all(installed.join("config")).unwrap();
        fs::write(
            installed.join("MANIFEST.json"),
            r#"{"schema":"rounds.tool/1","tool_id":"fixture","commit":"2222222222222222222222222222222222222222"}"#,
        )
        .unwrap();
        fs::write(
            installed.join("config/rounds.toml"),
            format!(
                "[toolchain]\ndriver = \"{}\"\n[budget]\nbuild_jobs = 1\n",
                "a".repeat(64)
            ),
        )
        .unwrap();
        fs::write(
            installed.join("config/gate.toml"),
            format!(
                r#"
schema = 1
[[suite]]
name = "c-tests"
needs = ["host"]
make = ["-C", "windrivers2", "fixture-c"]
timeout_s = {timeout}
results = "rounds-ctest"
"#
            ) + &first_trial.map_or_else(String::new, |name| {
                format!(
                    r#"
[[suite]]
name = "{name}"
needs = ["host"]
builtin = "{name}"
timeout_s = {timeout}
results = "exit"
"#
                )
            }),
        )
        .unwrap();

        let exe = installed.join("rounds");
        fs::write(&exe, r#"#!/bin/bash
if [[ $1 == __rounds-local-step ]]; then
    IFS= read -r -N 1 gate && [[ $gate == 1 ]] || exit 70
    shift 2
fi
case $2 in
    */toolchain-verify.json)
        printf '%s\n' '{"driver":{"digest":null,"status":"verified","failures":[]},"rust":{"digest":null,"status":"not-needed","failures":[]},"rust_digest":null,"diagnostics":[]}' > "${2%.json}.result"
        ;;
    */mutant-drop-check/request.json)
        if [[ -f ${BASH_SOURCE[0]%/*}/cancel-during-patch-load ]]; then
            printf 'loading patch\n' > "${2%/*}/stderr"
            : > "$HOME/../../cancel"
            exec /usr/bin/sleep 20
        fi
        printf 'worker isolation failed\n' > "${2%/*}/stderr"
        exit 4
        ;;
    */mutant-later/request.json)
        printf '%s\n' 'SUITES 1' 'CASE selected FAIL fixture' 'SUITE test_fixture total=1 passed=0 failed=1' > "${2%/*}/stdout"
        exit 1
        ;;
    */c-tests/request.json)
        printf '%s\n' 'SUITES 1' 'CASE selected PASS' 'SUITE test_fixture total=1 passed=1 failed=0' > "${2%/*}/stdout"
        ;;
    */base/request.json) exit 4 ;;
    *) exit 70 ;;
esac
"#).unwrap();
        fs::set_permissions(&exe, fs::Permissions::from_mode(0o755)).unwrap();
        let state = super::super::State::open(&work.workspace).unwrap();
        (fixture, state, exe)
    }

    #[test]
    fn gate_json_publishes_null_and_stops_after_an_infra_trial() {
        let (_fixture, state, exe) = trial_gate_fixture(5, None);
        let installed = exe.parent().unwrap().to_owned();
        super::super::tests::EXE_OVERRIDE.replace(Some(exe));
        for (suite, cancel) in [("mutants", false), ("fails-on-base", false), ("mutants", true)] {
            if cancel {
                fs::write(installed.join("cancel-during-patch-load"), b"").unwrap();
            }
            let (output, exit) = super::super::execute(
                &state,
                &super::super::tests::sample_document().caller,
                &[
                    "main".into(),
                    "--base".into(),
                    "main~1".into(),
                    "--card".into(),
                    "455".into(),
                    "--suite".into(),
                    suite.into(),
                    "--suite".into(),
                    "default-unchanged".into(),
                    "--no-cache".into(),
                ],
                true,
            )
            .unwrap();
            assert_eq!(exit, 4, "{output}");
            let result = rounds_core::result::Document::decode(output.as_bytes()).unwrap();
            let gate = &result.block["gate"];
            assert_eq!(gate["suites"][0]["status"], "infra");
            assert_eq!(gate["suites"][1]["status"], "not-run");
            if suite == "mutants" {
                assert_eq!(gate["mutants"], Value::Null);
                assert!(!output.contains(r#""detail":"infra""#));
                let log_path = |path| {
                    let log = result.evidence.iter().find(|entry| entry.path == path).unwrap();
                    state.path(format!("runs/{}/{}", result.job_id, log.path)).unwrap()
                };
                assert_eq!(
                    fs::read_to_string(log_path("evidence/gate/mutants/mutant-drop-check.log")).unwrap(),
                    if cancel {
                        "loading patch\n"
                    } else {
                        "worker isolation failed\n"
                    }
                );
                let suite_log = fs::read_to_string(log_path("evidence/gate/mutants/log.txt")).unwrap();
                let reason = if cancel {
                    "Cancelled"
                } else {
                    "worker infrastructure failure"
                };
                assert!(
                    suite_log.contains(&format!("mutant-drop-check: {reason}")),
                    "{suite_log}"
                );
                assert!(
                    !result
                        .evidence
                        .iter()
                        .any(|entry| entry.path.ends_with("/mutant-later.log"))
                );
            } else {
                assert_eq!(gate["fails_on_base"], Value::Null);
            }
        }
        super::super::tests::EXE_OVERRIDE.take();
    }

    fn with_contended_trial(
        suite: &str,
        shutdown: bool,
        verify: impl FnOnce(&super::super::State, Result<rounds_core::result::Document, Error>, std::time::Duration),
    ) {
        use super::super::{run_until, tests};
        use std::cell::Cell;
        use std::rc::Rc;
        use std::sync::mpsc;
        use std::time::{Duration, Instant};

        let (_fixture, state, exe) = trial_gate_fixture(1, Some(suite));
        tests::EXE_OVERRIDE.replace(Some(exe));
        let started = Rc::new(Cell::new(None));
        let polls = Cell::new(0);
        let (start, go) = mpsc::channel();
        let (ready, held) = mpsc::channel();
        let (release, done) = mpsc::channel();
        let (result, elapsed) = std::thread::scope(|scope| {
            let state = &state;
            scope.spawn(move || {
                go.recv_timeout(Duration::from_secs(10)).unwrap();
                let _lock = state.lock("scheduler", Duration::ZERO).unwrap();
                ready.send(()).unwrap();
                // Let the deadline expire even if trial shutdown polling is missing.
                let _ = done.recv_timeout(Duration::from_millis(1500));
            });
            let trial_started = Rc::clone(&started);
            tests::BEFORE_TRIAL_ADMISSION.replace(Some(Box::new(move || {
                start.send(()).unwrap();
                held.recv_timeout(Duration::from_secs(5)).unwrap();
                trial_started.set(Some(Instant::now()));
            })));
            let result = run_until(
                state,
                &tests::sample_document().caller,
                &[
                    "main".into(),
                    "--base".into(),
                    "main~1".into(),
                    "--card".into(),
                    "455".into(),
                ],
                &|| {
                    if shutdown && started.get().is_some() {
                        polls.set(polls.get() + 1);
                        // The first three polls bracket sampling and precede the
                        // first lock attempt. Raise shutdown on the first retry.
                        return polls.get() >= 4;
                    }
                    false
                },
            );
            let elapsed = started.get().map(|started| started.elapsed());
            let _ = release.send(());
            (result, elapsed)
        });
        tests::EXE_OVERRIDE.take();
        assert!(
            tests::BEFORE_TRIAL_ADMISSION.take().is_none(),
            "Gate never reached a trial"
        );
        verify(&state, result, elapsed.expect("trial admission did not start"));
    }

    fn assert_no_gate_pointer_or_queue(state: &super::super::State) {
        for path in ["state/gate", "state/queue"] {
            assert!(
                state.path(path).unwrap().read_dir().map_or_else(
                    |error| error.kind() == io::ErrorKind::NotFound,
                    |mut entries| entries.next().is_none()
                ),
                "{path} is not empty"
            );
        }
    }

    #[test]
    fn reviewer_gate_shutdown_during_nested_trial_is_not_published() {
        for suite in ["mutants", "fails-on-base"] {
            with_contended_trial(suite, true, |state, result, elapsed| {
                let failure = match result {
                    Err(error) => error,
                    Ok(doc) => panic!(
                        "{suite}: shutdown published {:?} with events {:?}",
                        doc.status, doc.infra_events
                    ),
                };
                assert_eq!(failure.code, 4, "{suite}");
                assert_eq!(failure.reason, "daemon shutdown", "{suite}");
                assert!(elapsed < std::time::Duration::from_secs(1), "{suite}: {elapsed:?}");
                assert_no_gate_pointer_or_queue(state);
                for entry in state.path("runs").unwrap().read_dir().unwrap() {
                    assert!(!entry.unwrap().path().join("result.json").exists(), "{suite}");
                }
            });
        }
    }

    #[test]
    fn trial_admission_deadline_records_infra_timeout() {
        with_contended_trial("fails-on-base", false, |state, result, _| {
            let doc = result.unwrap();
            assert_eq!(doc.status, rounds_core::result::Status::Infra);
            assert_eq!(doc.block["gate"]["suites"][1]["status"], "infra");
            assert_eq!(doc.infra_events.len(), 1);
            let event = &doc.infra_events[0];
            assert_eq!(event.kind, "timeout");
            assert_eq!(event.step, "c-tests");
            assert_eq!(event.detail, json!("step admission deadline exceeded"));
            assert_no_gate_pointer_or_queue(state);
        });
    }

    #[test]
    fn short_supervisor_deadline_covers_work_before_make() {
        use rounds_core::result::Status;
        use std::os::unix::fs::PermissionsExt;

        let (fixture, mut work, base, declaration) = Fixture::new("deadline", "new", "old");
        work.suite = suite::Suite::builtin("fails-on-base");
        let state = super::super::State::open(&fixture.0).unwrap();
        let mut document = super::super::tests::sample_document();
        fs::create_dir(fixture.0.join("tmp/mirror")).unwrap();
        fs::rename(&work.mirror, fixture.0.join("tmp/mirror/vgpu-drivers.git")).unwrap();
        document.inputs.tree = work.tree.clone();
        document.inputs.base_tree = Some(base.clone());
        document.evidence.clear();
        let id = document.job_id.clone();
        let mut job = state.scheduler().unwrap().create_admitted(document).unwrap();
        work.job_scratch = job.scratch().to_owned();
        work.suite_dir = work.job_scratch.join("fails-on-base");

        let exe = fixture.0.join("slow-worker");
        fs::write(
            &exe,
            r#"#!/bin/bash
if [[ $1 == __rounds-local-step ]]; then
    IFS= read -r -N 1 gate && [[ $gate == 1 ]] || exit 99
    shift
    exec "$@"
fi
printf 'loading patch\n' > "${2%/*}/stderr"
/usr/bin/sleep 3
exit 1
"#,
        )
        .unwrap();
        fs::set_permissions(&exe, fs::Permissions::from_mode(0o755)).unwrap();
        let run = format!("runs/{id}");
        let report = evaluate(&work, Some(&c_tests()), &base, &declaration, |trial, name| {
            let outcome = super::super::run_change_trial(&state, &mut job, &exe, &run, trial, "fails-on-base", name)?;
            assert!(matches!(outcome, StepOutcome::Timeout), "{outcome:?}");
            Ok(outcome)
        })
        .unwrap();
        assert_eq!(report.status, "fail");
        assert_eq!(report.rows[0]["status_on_base"], "no-result");
        assert_eq!(report.rows[0]["detail"], "timeout");
        assert_eq!(
            fs::read(
                state
                    .path(format!("{run}/evidence/gate/fails-on-base/base.log"))
                    .unwrap()
            )
            .unwrap(),
            b"loading patch\n"
        );
        assert!(
            job.result_mut()
                .infra_events
                .iter()
                .any(|event| event.kind == "timeout")
        );
        job.result_mut().block.get_mut("gate").unwrap()["fails_on_base"] = report.verdicts();
        job.finish(Status::Fail, "trial timed out").unwrap();
    }

    #[test]
    fn selects_only_the_named_case_and_classifies_missing_results() {
        let other_failure =
            b"SUITES 2\nCASE selected PASS\nSUITE test_fixture total=1 passed=1 failed=0\nCASE unrelated FAIL failure\n";
        assert_eq!(verdict(CASE, false, other_failure), Verdict::Pass);
        assert_eq!(verdict(CASE, false, b""), Verdict::BuildFailure);
        assert_eq!(verdict(CASE, true, b""), Verdict::NoResult("protocol-invalid"));
        for (output, reason) in [
            ("SUITES 1\n", "suite-missing"),
            (
                "SUITES 1\nSUITE test_fixture total=0 passed=0 failed=0\n",
                "case-missing",
            ),
            (
                "SUITES 1\nCASE selected PASS\nCASE selected PASS\nSUITE test_fixture total=2 passed=2 failed=0\n",
                "case-duplicate",
            ),
            (
                "SUITES 1\nCASE selected FAIL problem\nSUITE test_fixture total=1 passed=1 failed=0\n",
                "protocol-invalid",
            ),
        ] {
            assert_eq!(verdict(CASE, false, output.as_bytes()), Verdict::NoResult(reason));
        }
        assert_eq!(TrialResult::Timeout.verdict(CASE), Some(Verdict::NoResult("timeout")));
    }

    fn c_tests() -> suite::Suite {
        toml::from_str(
            r#"
name = "c-tests"
needs = ["host"]
make = ["-C", "windrivers2", "fixture-c"]
timeout_s = 1
results = "rounds-ctest"
"#,
        )
        .unwrap()
    }

    struct Fixture(PathBuf);

    impl Fixture {
        fn new(name: &str, expected: &str, mutant_value: &str) -> (Self, suite::Work, String, Declaration) {
            let fixture = loop {
                let seq = NEXT_FIXTURE.fetch_add(1, Ordering::Relaxed);
                let root = std::env::temp_dir().join(format!("rounds-change-{}-{seq}", std::process::id()));
                match fs::create_dir(&root) {
                    Ok(()) => break Self(root),
                    Err(err) if err.kind() == io::ErrorKind::AlreadyExists => continue,
                    Err(err) => panic!("{}: {err}", root.display()),
                }
            };
            let root = &fixture.0;
            let mirror = root.join("src");
            let scratch = root.join("tmp/scratch");
            let trial = scratch.join(name);
            let tests = mirror.join("windrivers2/tests/nested");
            let mutants = mirror.join("changes/455/mutants");
            fs::create_dir_all(&trial).unwrap();
            fs::create_dir_all(&tests).unwrap();
            fs::create_dir_all(&mutants).unwrap();
            git(&mirror, ["init", "-b", "main"]).unwrap();
            fs::write(mirror.join("driver"), "base\n").unwrap();
            fs::write(tests.join("obsolete"), "old\n").unwrap();
            let base = Self::commit(&mirror);
            fs::write(mirror.join("driver"), "candidate\n").unwrap();
            fs::remove_file(tests.join("obsolete")).unwrap();
            fs::write(tests.join("expected"), format!("{expected}\n")).unwrap();
            fs::write(mutants.parent().unwrap().join("change.toml"), DECLARATION).unwrap();
            fs::write(
                mutants.join("drop-check.patch"),
                format!("diff --git a/driver b/driver\n--- a/driver\n+++ b/driver\n@@ -1 +1 @@\n-candidate\n+{mutant_value}\n"),
            )
            .unwrap();
            let tree = Self::commit(&mirror);
            let bare = root.join("tmp/mirror.git");
            git(&mirror, ["clone", "--bare", ".", bare.to_str().unwrap()]).unwrap();
            let mirror = bare;
            let declaration = Declaration::load(&mirror, &tree, 455).unwrap().unwrap().unwrap();
            let work = suite::Work {
                suite: suite::Suite::builtin(name),
                suite_dir: trial,
                job_scratch: scratch,
                mirror,
                tree,
                driver: None,
                rust: None,
                workspace: root.clone(),
                jobs: 1,
                covered_goals: BTreeSet::new(),
                trial: None,
            };
            (fixture, work, base, declaration)
        }

        fn commit(repo: &Path) -> String {
            git(repo, ["add", "--", "driver", "windrivers2"]).unwrap();
            if repo.join("changes/455/change.toml").exists() {
                git(repo, ["add", "--", "changes/455"]).unwrap();
            }
            git(
                repo,
                [
                    "-c",
                    "user.email=gate@example.invalid",
                    "-c",
                    "user.name=Gate Fixture",
                    "commit",
                    "-m",
                    "fixture",
                ],
            )
            .unwrap();
            String::from_utf8(git(repo, ["rev-parse", "HEAD^{tree}"]).unwrap())
                .unwrap()
                .trim()
                .into()
        }

        fn run(work: &suite::Work, base: &str, declaration: &Declaration) -> (bool, Value) {
            let report = evaluate(work, Some(&c_tests()), base, declaration, |trial, _| {
                let out = File::create(trial.suite_dir.join("stdout")).map_err(infra)?;
                let err = File::create(trial.suite_dir.join("stderr")).map_err(infra)?;
                let git = suite::checkout(trial, &out, &err).map_err(infra)?;
                if !trial
                    .trial
                    .as_ref()
                    .unwrap()
                    .apply(trial, git, &out, &err)
                    .map_err(infra)?
                {
                    return Ok(StepOutcome::Exited(ExitStatus::from_raw(
                        i32::from(PATCH_REJECTED) << 8,
                    )));
                }
                let src = trial.suite_dir.join("src");
                let tests = src.join("windrivers2/tests/nested");
                assert!(!tests.join("obsolete").exists());
                let driver = fs::read_to_string(src.join("driver")).map_err(infra)?;
                let expected = fs::read_to_string(tests.join("expected")).map_err(infra)?;
                let pass = expected.lines().any(|value| driver.trim_end() == value);
                let verdict = if pass { "PASS" } else { "FAIL fixture mismatch" };
                writeln!(
                    &out,
                    "SUITES 1\nCASE selected {verdict}\nSUITE test_fixture total=1 passed={} failed={}",
                    u8::from(pass),
                    u8::from(!pass)
                )
                .map_err(infra)?;
                Ok(StepOutcome::Exited(ExitStatus::from_raw(i32::from(!pass) << 8)))
            })
            .unwrap();
            (report.status == "pass", json!(report.rows))
        }
    }

    impl Drop for Fixture {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.0).unwrap();
        }
    }

    #[test]
    fn rejects_test_that_passes_on_base() {
        let (_fixture, work, base, declaration) = Fixture::new("fails-on-base", "base\ncandidate", "mutant");
        let (pass, report) = Fixture::run(&work, &base, &declaration);
        assert!(!pass, "a passing test on base must fail the gate: {report}");
        assert_eq!(
            report,
            json!([{"case":CASE,"status_on_base":"pass","accepted":false,"detail":null}])
        );
    }

    #[test]
    fn one_base_trial_classifies_all_declared_cases() {
        let (_fixture, work, base, mut declaration) = Fixture::new("fails-on-base", "candidate", "mutant");
        declaration.new_tests.push("c-tests::test_fixture::second".into());
        let mut trials = 0;
        let report = evaluate(&work, Some(&c_tests()), &base, &declaration, |trial, name| {
            assert_eq!(name, "base");
            trials += 1;
            fs::write(
                trial.suite_dir.join("stdout"),
                "SUITES 1\nCASE selected FAIL fixture\nCASE second PASS\nSUITE test_fixture total=2 passed=1 failed=1\n",
            ).map_err(infra)?;
            Ok(StepOutcome::Exited(ExitStatus::from_raw(1 << 8)))
        }).unwrap();
        assert_eq!(trials, 1);
        assert_eq!(report.status, "fail");
        assert_eq!(report.rows[0]["status_on_base"], "fail");
        assert_eq!(report.rows[1]["status_on_base"], "pass");
    }

    #[test]
    fn accepts_named_failure_with_candidate_test_overlay() {
        let (_fixture, work, base, declaration) = Fixture::new("fails-on-base", "candidate", "mutant");
        let (pass, report) = Fixture::run(&work, &base, &declaration);
        assert!(pass, "{report}");
        assert_eq!(
            report,
            json!([{"case":CASE,"status_on_base":"fail","accepted":true,"detail":null}])
        );
    }

    #[test]
    fn reports_surviving_mutant_by_declared_name() {
        let (_fixture, work, base, declaration) = Fixture::new("mutants", "candidate\nsurvives", "survives");
        let (pass, report) = Fixture::run(&work, &base, &declaration);
        assert!(!pass, "{report}");
        assert_eq!(
            report,
            json!([{"name":"drop-check","test":CASE,"applied":true,"caught":false,"test_status":"pass","detail":null}])
        );
    }

    #[test]
    fn signalled_git_apply_is_infrastructure_failure() {
        use std::os::fd::OwnedFd;
        use std::os::unix::net::UnixStream;
        use std::process::Stdio;

        let (_fixture, work, _, _) = Fixture::new("signalled-apply", "candidate", "mutant");
        let log = File::create(work.job_scratch.join("apply.log")).unwrap();
        let (input, _keep_open) = UnixStream::pair().unwrap();
        // Keep real git blocked reading its patch from stdin while the watchdog
        // waits for exec and then kills that PID. TERM indicates a fixture timeout.
        let mut git = Command::new("/bin/bash");
        git.args([
            "-c",
            r#"
pid=$$
exec 3<&0
(
    for ((attempt=0; attempt<200; attempt++)); do
        if [[ /proc/$pid/exe -ef /usr/bin/git ]]; then
            kill -KILL "$pid"
            exit
        fi
        /usr/bin/sleep 0.01
    done
    kill -TERM "$pid"
) &
exec /usr/bin/git "$@" <&3
"#,
            "git-fixture",
        ])
        .stdin(Stdio::from(OwnedFd::from(input)))
        .current_dir(work.workspace.join("src"));
        let err = apply(git, Path::new("-"), &log, &log).unwrap_err();
        assert_eq!(
            err.to_string(),
            format!("git apply terminated abnormally: {}", ExitStatus::from_raw(9))
        );
    }

    #[test]
    fn catches_named_mutant_and_rejects_patch_that_does_not_apply() {
        let (_fixture, work, base, declaration) = Fixture::new("mutants", "candidate", "mutant");
        let (pass, report) = Fixture::run(&work, &base, &declaration);
        assert!(pass, "{report}");
        assert_eq!(
            report,
            json!([{"name":"drop-check","test":CASE,"applied":true,"caught":true,"test_status":"fail","detail":null}])
        );

        let mut work = work;
        work.tree.clone_from(&base);
        let bad_patch = work.workspace.join("tmp/invalid.patch");
        fs::copy(work.suite_dir.join("mutant-drop-check/mutant.patch"), &bad_patch).unwrap();
        let log = File::create(work.workspace.join("tmp/invalid.log")).unwrap();
        work.suite_dir = work.job_scratch.join("invalid");
        fs::create_dir(&work.suite_dir).unwrap();
        assert!(!apply(suite::checkout(&work, &log, &log).unwrap(), &bad_patch, &log, &log).unwrap());
    }
}
