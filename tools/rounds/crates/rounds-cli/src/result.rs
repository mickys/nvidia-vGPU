use crate::local::{error, json_output};
use rounds_core::board::{PostRecord, PostState};
use rounds_core::exchange::{process, stdin_digest};
use rounds_core::job::ShownResult;
use rounds_core::result::{Document, MissingRunBinding, ReferenceKind, Role, job_id_kind};
use rounds_core::state::{State, StateLock, utc_now};
use rounds_core::work::{Error, ErrorDetail, parse_card};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};
use std::ffi::OsString;
use std::fmt::Write as _;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{Duration, SystemTime};

pub const USAGE: &str = "rounds result show <job> [--candidate <commit>]\nrounds result diff <job-a> <job-b> [--candidate <commit>]\nrounds result post <job> [--card <card>]\nrounds result verify <job>";

pub enum Action<'a> {
    Show(&'a str, &'a str),
    Diff(&'a str, &'a str, &'a str),
    Post(&'a str, Option<u32>),
    Verify(&'a str),
}

fn parse_id(id: &OsString) -> Option<&str> {
    id.to_str().filter(|id| job_id_kind(id).is_some())
}

pub fn parse(args: &[OsString]) -> Result<Action<'_>, Error> {
    // Extract the first ID separately so all subcommands use the same path guard.
    let [sub, id, rest @ ..] = args else {
        return Err(error(64, USAGE));
    };
    let id = parse_id(id).ok_or_else(|| error(64, "invalid job ID"))?;
    match (sub.to_str(), rest) {
        (Some("show"), rest) => Ok(Action::Show(id, parse_candidate(rest)?)),
        (Some("diff"), [other, rest @ ..]) => Ok(Action::Diff(
            id,
            parse_id(other).ok_or_else(|| error(64, "invalid job ID"))?,
            parse_candidate(rest)?,
        )),
        (Some("post"), []) => Ok(Action::Post(id, None)),
        (Some("post"), [flag, card]) if flag == "--card" => {
            let card = card
                .to_str()
                .and_then(parse_card)
                .ok_or_else(|| error(64, "invalid card"))?;
            Ok(Action::Post(id, Some(card)))
        }
        (Some("verify"), []) => Ok(Action::Verify(id)),
        _ => Err(error(64, USAGE)),
    }
}

fn parse_candidate(args: &[OsString]) -> Result<&str, Error> {
    match args {
        [] => Ok("refs/heads/main"),
        [flag, candidate] if flag == "--candidate" => match candidate.to_str() {
            Some("main") => Ok("refs/heads/main"),
            Some(candidate) if oid(candidate) || rounds_core::work::valid_queue_ref(candidate) => Ok(candidate),
            _ => Err(error(64, "invalid ancestry candidate")),
        },
        _ => Err(error(64, USAGE)),
    }
}

fn oid(text: &str) -> bool {
    text.len() == 40 && text.bytes().all(|byte| byte.is_ascii_hexdigit())
}

fn invalid_result(path: &Path, problem: impl ToString) -> Error {
    let problem = problem.to_string();
    Error {
        detail: Some(ErrorDetail::InvalidResult {
            path: path.into(),
            problem: problem.clone(),
        }),
        ..error(3, problem)
    }
}

fn read(state: &State, id: &str) -> Result<(PathBuf, Vec<u8>), Error> {
    let path = state.path(format!("runs/{id}/result.json"))?;
    let bytes = fs::read(&path).map_err(|err| invalid_result(&path, err))?;
    Ok((path, bytes))
}

fn decode(id: &str, path: &Path, bytes: &[u8]) -> Result<Document, Error> {
    check_id(
        id,
        path,
        Document::decode(bytes).map_err(|err| invalid_result(path, err))?,
    )
}

fn check_id(id: &str, path: &Path, document: Document) -> Result<Document, Error> {
    if document.job_id != id {
        return Err(invalid_result(path, "result job ID disagrees with its directory"));
    }
    Ok(document)
}

fn pending(id: &str, status: &'static str, json: bool) -> Result<(String, u8), Error> {
    let output = if json {
        json_output(&ShownResult::Pending {
            schema: "rounds.pending/1",
            job_id: id.into(),
            exit_code: 7,
            state: status,
            queue_position: None,
        })?
    } else {
        format!("{id}: {status}\n")
    };
    Ok((output, 7))
}

fn job_state(state: &State, id: &str) -> Result<Option<&'static str>, Error> {
    match rounds_core::job::show_result(state, id)? {
        ShownResult::Pending { state: status, .. } => Ok(Some(status)),
        ShownResult::Complete => Ok(None),
    }
}

fn show(state: &State, id: &str, candidate: &str, json: bool, stderr: &mut String) -> Result<(String, u8), Error> {
    if let Some(status) = job_state(state, id)? {
        return pending(id, status, json);
    }
    let (path, bytes) = read(state, id)?;
    let mut doc = decode(id, &path, &bytes)?;
    if doc.binding.is_some() {
        let candidate = resolve_ancestry_candidate(state, candidate);
        annotate_ancestor(&mut doc.binding, doc.inputs.commit.as_deref(), &candidate, stderr);
    }
    let output = if json {
        json_output(&doc)?
    } else {
        format!("{}: {}\n", doc.job_id, doc.summary)
    };
    Ok((output, 0))
}

const ANCESTRY_FIELD: &str = "tree_is_ancestor_of_candidate";

fn annotate_ancestor(
    binding: &mut Option<Value>,
    commit: Option<&str>,
    candidate: &Result<(PathBuf, String), String>,
    stderr: &mut String,
) {
    let Some(binding) = binding.as_mut().and_then(Value::as_object_mut) else {
        return;
    };
    let value = commit
        .ok_or("result has no commit")
        .map_err(str::to_owned)
        .and_then(|commit| ancestry(commit, candidate));
    let value = match value {
        Ok(ancestor) => Some(ancestor),
        Err(reason) => {
            stderr.push_str(&format!("warning: ancestry unavailable: {reason}\n"));
            None
        }
    };
    binding.insert(ANCESTRY_FIELD.into(), json!(value));
}

fn resolve_ancestry_candidate(state: &State, candidate: &str) -> Result<(PathBuf, String), String> {
    let mirror = state.path(rounds_core::work::MIRROR).map_err(|err| err.to_string())?;
    let commit = if oid(candidate) {
        let candidate = candidate.to_ascii_lowercase();
        let object = ancestry_git(&mirror, &["git", "cat-file", "-t", &candidate])?;
        if object.exit != Some(0) || object.stdout.as_deref().map(str::trim) != Some("commit") {
            return Err(format!("candidate {candidate} is not a commit in the mirror"));
        }
        candidate
    } else {
        let revision = format!("{candidate}^{{commit}}");
        let resolved = ancestry_git(&mirror, &["git", "rev-parse", "--verify", &revision])?;
        if resolved.exit != Some(0) {
            return Err(format!(
                "git rev-parse for candidate {candidate} exited {:?}: {}",
                resolved.exit,
                resolved.stderr.as_deref().unwrap_or_default().trim()
            ));
        }
        match resolved.stdout.as_deref().map(str::trim) {
            Some(commit) if oid(commit) => commit.to_owned(),
            _ => return Err(format!("candidate {candidate} is not a commit in the mirror")),
        }
    };
    Ok((mirror, commit))
}

fn ancestry(commit: &str, candidate: &Result<(PathBuf, String), String>) -> Result<bool, String> {
    if !oid(commit) {
        return Err("result inputs.commit is not a commit ID".into());
    }
    let (mirror, candidate) = candidate.as_ref().map_err(Clone::clone)?;
    let exchange = ancestry_git(mirror, &["git", "merge-base", "--is-ancestor", commit, candidate])?;
    match exchange.exit {
        Some(0) => Ok(true),
        Some(1) => Ok(false),
        exit => Err(format!(
            "git merge-base exited {exit:?}: {}",
            exchange.stderr.as_deref().unwrap_or_default().trim()
        )),
    }
}

fn ancestry_git(mirror: &Path, argv: &[&str]) -> Result<rounds_core::exchange::Exchange, String> {
    let mut command = Command::new(argv[0]);
    command
        .env_clear()
        .envs(std::env::var_os("PATH").map(|path| ("PATH", path)))
        .env("GIT_CONFIG_NOSYSTEM", "1")
        .env("GIT_CONFIG_GLOBAL", "/dev/null")
        .arg("--git-dir")
        .arg(mirror)
        .args(&argv[1..]);
    process::run(
        command,
        argv.iter().map(ToString::to_string).collect(),
        b"",
        Duration::from_secs(30),
    )
    .map_err(|err| err.to_string())
}

pub fn execute(
    state: &State,
    root: &Path,
    role: Role,
    action: Action<'_>,
    json: bool,
    stderr: &mut String,
) -> Result<(String, u8), Error> {
    match action {
        Action::Show(id, candidate) => show(state, id, candidate, json, stderr),
        Action::Diff(a, b, candidate) => {
            let mut docs = Vec::new();
            for id in [a, b] {
                if let Some(status) = job_state(state, id)? {
                    return pending(id, status, json);
                }
                let (path, bytes) = read(state, id)?;
                docs.push(decode(id, &path, &bytes)?);
            }
            let right = docs.pop().unwrap();
            let left = docs.pop().unwrap();
            if left.kind != right.kind {
                return Err(error(2, "cannot diff results of different kinds"));
            }
            let mut output = diff(&left, &right);
            if let Some(binding) = &mut output.binding {
                let candidate = resolve_ancestry_candidate(state, candidate);
                annotate_ancestor(&mut binding.a, left.inputs.commit.as_deref(), &candidate, stderr);
                annotate_ancestor(&mut binding.b, right.inputs.commit.as_deref(), &candidate, stderr);
            }
            Ok((json_output(&output)?, 0))
        }
        Action::Verify(id) => {
            if let Some(status) = job_state(state, id)? {
                return pending(id, status, json);
            }
            let verified = (|| {
                let (path, bytes) = read(state, id)?;
                let doc = decode(id, &path, &bytes)?;
                Ok::<_, Error>(doc.verify_evidence(path.parent().expect("result has a parent")))
            })();
            let bad = verified.unwrap_or_else(|err| {
                vec![rounds_core::result::BadEvidence {
                    path: "result.json".into(),
                    expected: "rounds.result/1".into(),
                    actual: Some(err.reason),
                }]
            });
            let code = if bad.is_empty() { 0 } else { 3 };
            #[derive(serde::Serialize)]
            struct Verification {
                schema: &'static str,
                bad: Vec<rounds_core::result::BadEvidence>,
                exit_code: u8,
            }
            let output = if json {
                json_output(&Verification {
                    schema: "rounds.result-verify/1",
                    bad,
                    exit_code: code,
                })?
            } else if code == 0 {
                format!("{id}: verified\n")
            } else {
                format!("{id}: {} invalid entries\n", bad.len())
            };
            Ok((output, code))
        }
        Action::Post(id, card) => {
            authorize_post(role)?;
            Ok((json_output(&dispatch_post(state, root, id, card)?)?, 0))
        }
    }
}

#[derive(Serialize)]
struct DiffEntry<'a> {
    name: &'a str,
    a: Option<&'a Value>,
    b: Option<&'a Value>,
}

#[derive(serde::Serialize)]
struct ResultDiff<'a> {
    schema: &'static str,
    a: DiffHeader<'a>,
    b: DiffHeader<'a>,
    tests: Vec<DiffEntry<'a>>,
    binding: Option<BindingDiff>,
    judged: Vec<DiffEntry<'a>>,
    exit_code: u8,
}

#[derive(Serialize)]
struct BindingDiff {
    a: Option<Value>,
    b: Option<Value>,
}

#[derive(Serialize)]
struct DiffHeader<'a> {
    job_id: &'a str,
    kind: &'a str,
    status: rounds_core::result::Status,
}

impl<'a> From<&'a Document> for DiffHeader<'a> {
    fn from(doc: &'a Document) -> Self {
        Self {
            job_id: &doc.job_id,
            kind: &doc.kind,
            status: doc.status,
        }
    }
}

fn diff<'a>(a: &'a Document, b: &'a Document) -> ResultDiff<'a> {
    fn tests(doc: &Document) -> BTreeMap<&str, &Value> {
        let collection = match doc.kind.as_str() {
            "run" => "tests",
            "gate" => "suites",
            _ => return BTreeMap::new(),
        };
        doc.block[&doc.kind][collection]
            .as_array()
            .into_iter()
            .flatten()
            .filter_map(|test| Some((test["name"].as_str()?, test)))
            .collect()
    }
    let left = tests(a);
    let right = tests(b);
    let names = left.keys().chain(right.keys()).copied().collect::<BTreeSet<_>>();
    let mut verdicts = Vec::new();
    let mut judged = Vec::new();
    for name in names {
        let l = left.get(name);
        let r = right.get(name);
        let a = l.and_then(|test| test.get("status"));
        let b = r.and_then(|test| test.get("status"));
        if a != b {
            verdicts.push(DiffEntry { name, a, b });
        }
        let a = l.and_then(|test| test.get("judged_lines"));
        let b = r.and_then(|test| test.get("judged_lines"));
        if a != b {
            judged.push(DiffEntry { name, a, b });
        }
    }
    let without_ancestry = |binding: &Option<Value>| {
        let mut binding = binding.clone();
        if let Some(fields) = binding.as_mut().and_then(Value::as_object_mut) {
            fields.remove(ANCESTRY_FIELD);
        }
        binding
    };
    let binding_a = without_ancestry(&a.binding);
    let binding_b = without_ancestry(&b.binding);
    ResultDiff {
        schema: "rounds.result-diff/1",
        a: a.into(),
        b: b.into(),
        tests: verdicts,
        binding: (binding_a != binding_b).then_some(BindingDiff {
            a: binding_a,
            b: binding_b,
        }),
        judged,
        exit_code: 0,
    }
}

/// Post the immutable result after publication. An automatic caller checks
/// `--no-post` and rehearsal mode before dispatch and handles any post error
/// separately from the already determined job status.
pub(crate) fn dispatch_post(state: &State, root: &Path, id: &str, card: Option<u32>) -> Result<Posted, Error> {
    let executable = std::env::current_exe()?.canonicalize()?;
    let config = post_config(root, &executable)?;
    dispatch_post_with_board(state, id, card, || T3Board::load(&config, state, id))
}

#[cfg(target_os = "linux")]
pub(crate) fn post_run(state: &State, result: &Document) -> io::Result<()> {
    let root = state.tmp().parent().expect("tmp has a workspace root");
    let executable = std::env::current_exe()?.canonicalize()?;
    let Some(own_root) = crate::local::installed_root(&executable) else {
        return Err(io::Error::other("result post requires an installed binary"));
    };
    if !crate::local::same_root(own_root, root)? {
        eprintln!("post: skipped (rehearsal root)");
        return Ok(());
    }
    dispatch_post(state, root, &result.job_id, None)
        .map(|_| ())
        .map_err(|error| io::Error::other(error.reason))
}

fn dispatch_post_with_board<B: Board>(
    state: &State,
    id: &str,
    card: Option<u32>,
    board: impl FnOnce() -> Result<B, Error>,
) -> Result<Posted, Error> {
    let (doc, bytes) = post_input(state, id)?;
    post(state, &board()?, &doc, card, &bytes)
}

fn post_input(state: &State, id: &str) -> Result<(Document, Vec<u8>), Error> {
    if job_state(state, id)?.is_some() {
        return Err(error(2, format!("{id} has no result yet")));
    }
    let (path, bytes) = read(state, id)?;
    let doc = Document::decode(&bytes).map_err(|err| {
        if err.get_ref().is_some_and(|cause| cause.is::<MissingRunBinding>()) {
            error(2, err.to_string())
        } else {
            invalid_result(&path, err)
        }
    })?;
    let doc = check_id(id, &path, doc)?;
    Ok((doc, bytes))
}

fn authorize_post(role: Role) -> Result<(), Error> {
    if matches!(role, Role::Coordinator | Role::Owner) {
        Ok(())
    } else {
        Err(error(2, format!("role {} may not call result post", status_text(role))))
    }
}

fn post_config(root: &Path, executable: &Path) -> Result<PathBuf, Error> {
    let own_root =
        crate::local::installed_root(executable).ok_or_else(|| error(2, "result post requires an installed binary"))?;
    if !crate::local::same_root(own_root, root)? {
        return Err(error(2, "rehearsal root: result post is off"));
    }
    Ok(executable.with_file_name("config").join("rounds.toml"))
}

trait Board {
    fn prove(&self, card: u32, step: PostStep) -> Result<(), Error>;
    fn contains(&self, card: u32, step: PostStep, expected: &str) -> Result<bool, Error>;
    fn comment(&self, card: u32, body: &str) -> Result<(), Error>;
    fn attach(&self, card: u32, name: &str, bytes: &[u8]) -> Result<(), Error>;
}

#[derive(Clone, Copy)]
enum PostStep {
    Comment,
    Attachment,
}

impl PostStep {
    fn name(self) -> &'static str {
        match self {
            Self::Comment => "post-comment",
            Self::Attachment => "post-attachment",
        }
    }

    fn failure(self, reason: impl Into<String>, timeout_s: Option<u64>) -> Error {
        Error {
            code: 4,
            reason: reason.into(),
            detail: Some(ErrorDetail::External {
                step: self.name().into(),
                timeout_s,
            }),
        }
    }
}

fn save_post(record: &mut PostRecord, state: &State, path: &Path) -> Result<(), Error> {
    record.updated_utc = utc_now();
    state.json(path, record)?;
    #[cfg(test)]
    tests::post_checkpoint(record);
    Ok(())
}

fn post_step(record: &mut PostRecord, step: PostStep) -> &mut PostState {
    match step {
        PostStep::Comment => &mut record.comment,
        PostStep::Attachment => &mut record.attachment,
    }
}

#[derive(Serialize)]
pub(crate) struct Posted {
    schema: &'static str,
    job_id: String,
    card: u32,
    comment: &'static str,
    attachment: &'static str,
    attempts: u64,
    exit_code: u8,
}

const POST_LOCK_WAIT: Duration = Duration::from_secs(240);

fn post_lock(state: &State, id: &str, wait: Duration) -> Result<StateLock, Error> {
    state.lock(&format!("post-{id}"), wait).map_err(|err| {
        if err.kind() == io::ErrorKind::TimedOut {
            Error {
                detail: Some(ErrorDetail::External {
                    step: "post-lock".into(),
                    timeout_s: Some(POST_LOCK_WAIT.as_secs()),
                }),
                ..error(4, err.to_string())
            }
        } else {
            err.into()
        }
    })
}

fn post(state: &State, board: &impl Board, doc: &Document, card: Option<u32>, bytes: &[u8]) -> Result<Posted, Error> {
    post_with_wait(state, board, doc, card, bytes, POST_LOCK_WAIT)
}

fn post_with_wait(
    state: &State,
    board: &impl Board,
    doc: &Document,
    card: Option<u32>,
    bytes: &[u8],
    wait: Duration,
) -> Result<Posted, Error> {
    let _lock = post_lock(state, &doc.job_id, wait)?;
    post_locked(state, board, doc, card, bytes)
}

fn post_locked(
    state: &State,
    board: &impl Board,
    doc: &Document,
    card: Option<u32>,
    bytes: &[u8],
) -> Result<Posted, Error> {
    let path = state.path(format!("state/posts/{}.json", doc.job_id))?;
    let hash = stdin_digest(bytes);
    let mut record = match fs::read(&path) {
        Ok(data) => {
            let record: PostRecord = serde_json::from_slice(&data).map_err(|err| error(70, err.to_string()))?;
            if record.schema != "rounds.post/1" || record.job_id != doc.job_id || record.result_sha256 != hash {
                return Err(error(70, "post record disagrees with result"));
            }
            if card.is_some_and(|card| card != record.card) {
                return Err(error(2, "result already has a post record for a different card"));
            }
            record
        }
        Err(err) if err.kind() == io::ErrorKind::NotFound => {
            let card = card.or(doc.caller.card).ok_or_else(|| error(2, "result has no card"))?;
            PostRecord::pending(doc, card, bytes)
        }
        Err(err) => return Err(err.into()),
    };
    let body = comment(doc, bytes)?;
    let name = format!("result-{}.json", doc.job_id);
    let mut outcomes = ["already-present"; 2];
    if !record.is_complete() {
        if record.attempts == 0 {
            record.save_first_attempt(state)?;
        }
        record.attempts += 1;
    }
    let mut proved = false;
    for (index, step) in [PostStep::Comment, PostStep::Attachment].into_iter().enumerate() {
        let previous = *post_step(&mut record, step);
        if previous == PostState::Done {
            continue;
        }
        *post_step(&mut record, step) = PostState::Started;
        save_post(&mut record, state, &path)?;
        let result = (|| {
            let expected = match step {
                PostStep::Comment => body.lines().next().expect("comment has a header"),
                PostStep::Attachment => &name,
            };
            if previous == PostState::Started {
                let present = board.contains(record.card, step, expected)?;
                proved = true;
                if present {
                    return Ok("already-present");
                }
            }
            if !proved {
                board.prove(record.card, step)?;
                proved = true;
            }
            match step {
                PostStep::Comment => board.comment(record.card, &body)?,
                PostStep::Attachment => board.attach(record.card, &name, bytes)?,
            }
            Ok("posted")
        })();
        match result {
            Ok(outcome) => {
                *post_step(&mut record, step) = PostState::Done;
                record.last_error = None;
                save_post(&mut record, state, &path)?;
                outcomes[index] = outcome;
            }
            Err(err) => {
                let err: Error = err;
                record.last_error = Some(err.reason.clone());
                save_post(&mut record, state, &path)?;
                return Err(err);
            }
        }
    }
    Ok(Posted {
        schema: "rounds.result-post/1",
        job_id: record.job_id,
        card: record.card,
        comment: outcomes[0],
        attachment: outcomes[1],
        attempts: record.attempts,
        exit_code: 0,
    })
}

const RETRY_INTERVAL: Duration = Duration::from_secs(10 * 60);

fn posts(state: &State) -> io::Result<Vec<String>> {
    let entries = match fs::read_dir(state.path("state/posts")?) {
        Ok(entries) => entries,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(err) => return Err(err),
    };
    let mut ids = Vec::new();
    for entry in entries {
        let entry = entry?;
        if let Some(id) = entry.file_name().to_str().and_then(|name| name.strip_suffix(".json"))
            && job_id_kind(id).is_some()
        {
            ids.push(id.to_owned());
        }
    }
    ids.sort_unstable();
    Ok(ids)
}

#[derive(PartialEq)]
enum Retry {
    Wait,
    Due,
    Expired,
}

fn retry_state(state: &State, id: &str, now: SystemTime) -> Result<(PostRecord, Retry), Error> {
    let path = state.path(format!("state/posts/{id}.json"))?;
    let file = fs::File::open(path)?;
    let record: PostRecord = serde_json::from_reader(&file).map_err(|err| error(70, err.to_string()))?;
    if record.schema != "rounds.post/1" || record.job_id != id {
        return Err(error(70, "invalid post record identity"));
    }
    let timing = if record.is_complete() {
        Retry::Wait
    } else if record.attempts == 0 {
        Retry::Due
    } else {
        let latest = file.metadata()?.modified()?;
        if record.retry_expired(state, now)? {
            Retry::Expired
        } else if now.duration_since(latest).unwrap_or_default() >= RETRY_INTERVAL {
            Retry::Due
        } else {
            Retry::Wait
        }
    };
    Ok((record, timing))
}

fn retry_post<B: Board>(
    state: &State,
    id: &str,
    now: SystemTime,
    board: impl FnOnce() -> Result<B, Error>,
) -> Result<(), Error> {
    let _lock = match post_lock(state, id, Duration::ZERO) {
        Ok(lock) => lock,
        Err(err) if err.code == 4 => return Ok(()),
        Err(err) => return Err(err),
    };
    let (record, timing) = retry_state(state, id, now)?;
    if timing == Retry::Due {
        let (doc, bytes) = post_input(state, id)?;
        post_locked(state, &board()?, &doc, Some(record.card), &bytes)?;
    }
    Ok(())
}

pub(super) fn retry_posts(state: &State, stopping: impl Fn() -> bool) -> Result<(), Error> {
    let executable = std::env::current_exe()?.canonicalize()?;
    let root = state.tmp().parent().expect("tmp has a workspace root");
    let Some(own_root) = crate::local::installed_root(&executable) else {
        return Ok(());
    };
    if !crate::local::same_root(own_root, root)? {
        return Ok(());
    }
    let config = post_config(root, &executable)?;
    for id in posts(state)? {
        if stopping() {
            break;
        }
        if let Err(err) = retry_post(state, &id, SystemTime::now(), || T3Board::load(&config, state, &id)) {
            eprintln!("{id}: card post retry: {}", err.reason);
        }
    }
    Ok(())
}

pub(super) fn expired_posts(state: &State) -> Result<Vec<rounds_core::job::Attention>, Error> {
    let now = SystemTime::now();
    let mut expired = Vec::new();
    for id in posts(state)? {
        let (record, timing) = retry_state(state, &id, now)?;
        if timing == Retry::Expired {
            let path = state.path(format!("state/posts/{id}.json"))?;
            expired.push(rounds_core::job::Attention::expired_post(id, path, record.last_error));
        }
    }
    Ok(expired)
}

fn short(text: &str) -> &str {
    let end = text.char_indices().nth(8).map_or(text.len(), |(offset, _)| offset);
    &text[..end]
}

fn status_text<T: serde::Serialize>(status: T) -> String {
    serde_json::to_value(status)
        .expect("serializable status")
        .as_str()
        .expect("string status")
        .to_owned()
}

fn comment(doc: &Document, bytes: &[u8]) -> Result<String, Error> {
    let status = status_text(doc.status).to_ascii_uppercase();
    let mut body = format!("rounds {} {}: {status}\n", doc.kind, doc.job_id);
    if doc.kind == "run" {
        let run = doc.run_block()?;
        if doc.binding.is_some() {
            let binding = doc.binding_block()?;
            writeln!(
                body,
                "tree {} profile {} artifact {} base {} slot {} windows {} host {}",
                short(&binding.tree),
                binding.profile,
                short(&binding.artifact_key),
                binding.base_id,
                run.slot,
                binding.windows_build,
                binding.host.nvidia_driver_version
            )
            .unwrap();
        }
        for test in run.tests {
            let exit = test
                .exit_code
                .map_or_else(|| "null".to_owned(), |code| code.to_string());
            write!(
                body,
                "  {}: {} (exit {exit}, expected {})",
                test.name,
                status_text(test.status),
                test.expected_exit
            )
            .unwrap();
            if test.reference.kind != ReferenceKind::None {
                write!(
                    body,
                    ", reference {} {}",
                    status_text(test.reference.kind),
                    short(test.reference.capture_key.as_deref().unwrap_or("null"))
                )
                .unwrap();
            }
            body.push('\n');
        }
    }
    let kinds = doc
        .infra_events
        .iter()
        .map(|event| event.kind.as_str())
        .collect::<BTreeSet<_>>();
    let kinds = kinds.into_iter().collect::<Vec<_>>().join(", ");
    write!(body, "infra: {} events", doc.infra_events.len()).unwrap();
    if !kinds.is_empty() {
        write!(body, " ({kinds})").unwrap();
    }
    body.push('\n');
    writeln!(
        body,
        "evidence: tmp/runs/{}/ (result.json sha256 {}); removed by gc when the card is Done",
        doc.job_id,
        short(&stdin_digest(bytes))
    )
    .unwrap();
    Ok(body)
}

#[derive(Deserialize)]
struct Site {
    board: BoardConfig,
}

#[derive(Deserialize)]
struct BoardConfig {
    t3kb: PathBuf,
    board: String,
    board_id: String,
    thread_id: String,
    cwd: PathBuf,
    agent: String,
}

struct T3Board<'a> {
    config: BoardConfig,
    state: &'a State,
    job_id: &'a str,
}

fn is_uuid(value: &str) -> bool {
    value.len() == 36
        && value.bytes().enumerate().all(|(index, byte)| match index {
            8 | 13 | 18 | 23 => byte == b'-',
            _ => byte.is_ascii_hexdigit(),
        })
}

impl<'a> T3Board<'a> {
    fn load(config: &Path, state: &'a State, job_id: &'a str) -> Result<Self, Error> {
        let actual = config
            .canonicalize()
            .map_err(|err| error(2, format!("{}: {err}", config.display())))?;
        if actual != config {
            return Err(error(2, "result post requires its own installed config"));
        }
        let source = fs::read_to_string(config).map_err(|err| error(2, format!("{}: {err}", config.display())))?;
        let site: Site = toml::from_str(&source).map_err(|err| error(2, err.to_string()))?;
        if site.board.board != "thread" || site.board.thread_id.trim().is_empty() || !is_uuid(&site.board.board_id) {
            return Err(error(
                2,
                "result post requires a thread board with a board UUID and thread ID",
            ));
        }
        Ok(Self {
            config: site.board,
            state,
            job_id,
        })
    }

    fn call(&self, step: PostStep, tool: &str, card: u32, args: &[String]) -> Result<Value, Error> {
        let mut command = Command::new(&self.config.t3kb);
        command
            .env_clear()
            .envs(std::env::var_os("HOME").map(|home| ("HOME", home)))
            .env("PATH", "/usr/local/bin:/usr/bin:/bin")
            .env("T3_KB_THREAD", &self.config.thread_id)
            .arg(tool)
            .arg(format!("card={card}"))
            .arg(format!("thread_id={}", self.config.thread_id))
            .arg(format!("cwd={}", self.config.cwd.display()));
        if tool != "kb_get_card" {
            command.arg(format!("agent={}", self.config.agent));
        }
        command.args(args);
        let response = process::run(command, vec![tool.into()], b"", Duration::from_secs(60))
            .map_err(|err| step.failure(err.to_string(), (err.kind() == io::ErrorKind::TimedOut).then_some(60)))?;
        let value = serde_json::from_str::<Value>(response.stdout.as_deref().unwrap_or_default());
        if let Ok(value) = value
            && response.exit == Some(0)
            && value.is_object()
            && value["isError"] != Value::Bool(true)
            && value.get("error").is_none()
        {
            if tool == "kb_get_card" || value.get("board").is_some() {
                let kind = value.pointer("/board/kind").and_then(Value::as_str).unwrap_or("null");
                let id = value.pointer("/board/id").and_then(Value::as_str).unwrap_or("null");
                if kind != "thread" || id != self.config.board_id {
                    return Err(step.failure(format!("wrong board {kind} {id}"), None));
                }
            }
            return Ok(value);
        }
        Err(step.failure(
            format!(
                "t3-kb {tool} failed (exit {:?}): {}",
                response.exit,
                response.stderr.as_deref().unwrap_or_default().trim()
            ),
            None,
        ))
    }

    fn payload_path(&self, step: PostStep) -> Result<PathBuf, Error> {
        Ok(self
            .state
            .path(format!("state/posts/{}.{}.payload", self.job_id, step.name()))?)
    }

    fn write_payload(&self, card: u32, step: PostStep, mut args: Vec<String>, payload: &[u8]) -> Result<(), Error> {
        // Reuse the same path under the job's post lock if a previous attempt was killed.
        let path = self.payload_path(step)?;
        self.state.write(&path, payload)?;
        let (tool, key) = match step {
            PostStep::Comment => ("kb_comment", "body"),
            PostStep::Attachment => ("kb_attach", "content"),
        };
        args.push(format!("{key}=@{}", path.display()));
        let result = self.call(step, tool, card, &args);
        let cleanup = self.state.remove(&path);
        result?;
        cleanup?;
        Ok(())
    }
}

impl Board for T3Board<'_> {
    fn prove(&self, card: u32, step: PostStep) -> Result<(), Error> {
        self.call(step, "kb_get_card", card, &[])?;
        Ok(())
    }

    fn contains(&self, card: u32, step: PostStep, expected: &str) -> Result<bool, Error> {
        let response = self.call(step, "kb_get_card", card, &[])?;
        let (collection, field) = match step {
            PostStep::Comment => ("comments", "body"),
            PostStep::Attachment => ("assets", "name"),
        };
        let invalid = || step.failure(format!("invalid t3-kb card {card} {collection} reply"), None);
        let entries = response[collection].as_array().ok_or_else(invalid)?;
        let mut found = false;
        for entry in entries {
            let value = entry[field].as_str().ok_or_else(invalid)?;
            found |= match step {
                PostStep::Comment => value.lines().next() == Some(expected),
                PostStep::Attachment => value == expected,
            };
        }
        if found {
            self.state.remove(self.payload_path(step)?)?;
        }
        Ok(found)
    }

    fn comment(&self, card: u32, body: &str) -> Result<(), Error> {
        self.write_payload(card, PostStep::Comment, Vec::new(), body.as_bytes())
    }

    fn attach(&self, card: u32, name: &str, bytes: &[u8]) -> Result<(), Error> {
        self.write_payload(
            card,
            PostStep::Attachment,
            vec!["kind=text".into(), format!("name={name}")],
            bytes,
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const GATE: &[u8] = include_bytes!("../../../tests/fixtures/results/gate.json");
    const BUILD: &[u8] = include_bytes!("../../../tests/fixtures/results/build.json");
    const RUN: &[u8] = include_bytes!("../../../tests/fixtures/results/run.json");
    const COMMENT: &str = include_str!("../../../tests/fixtures/results/run-comment.txt");

    #[test]
    fn golden_results_encode_identically_in_two_directories() {
        let temp = std::env::temp_dir().join(format!("rounds-result-golden-{}", std::process::id()));
        for fixture in [GATE, BUILD, RUN] {
            let doc = Document::decode(fixture).unwrap();
            let encode = |side: &str| {
                let job_dir = temp.join(side).join(&doc.job_id);
                let result = job_dir.join("result.json");
                let evidence = job_dir.join(&doc.evidence[0].path);
                fs::create_dir_all(evidence.parent().unwrap()).unwrap();
                fs::write(&evidence, b"fixture evidence\n").unwrap();
                fs::write(&result, fixture).unwrap();
                let doc = Document::decode(&fs::read(result).unwrap()).unwrap();
                assert!(doc.verify_evidence(&job_dir).is_empty());
                fs::write(evidence, b"changed evidence\n").unwrap();
                assert_eq!(doc.verify_evidence(&job_dir).len(), 1);
                doc.encode().unwrap()
            };
            let a = encode("a");
            let b = encode("b");
            assert_eq!(a, b);
            assert_eq!(std::str::from_utf8(&a).unwrap(), std::str::from_utf8(fixture).unwrap());
        }
        fs::remove_dir_all(temp).unwrap();
    }

    #[test]
    fn rejects_parent_component_in_evidence_path() {
        let mut raw: Value = serde_json::from_slice(RUN).unwrap();
        raw["evidence"][0]["path"] = json!("evidence/../outside.txt");
        let err = Document::decode(&serde_json::to_vec(&raw).unwrap()).unwrap_err();
        assert!(err.to_string().contains("invalid evidence path"));
    }

    #[test]
    fn accepts_additive_fields_and_rejects_wrong_major_or_kind() {
        for (field, value) in [
            ("schema", json!("rounds.result/2")),
            ("kind", json!("other")),
            ("binding", Value::Null),
        ] {
            let mut raw: Value = serde_json::from_slice(RUN).unwrap();
            raw[field] = value;
            assert!(Document::decode(&serde_json::to_vec(&raw).unwrap()).is_err(), "{field}");
        }
        let mut raw: Value = serde_json::from_slice(RUN).unwrap();
        raw["additive"] = json!(true);
        raw["run"]["tests"][0]["judged_lines"][0]["unknown"] = json!(false);
        Document::decode(&serde_json::to_vec(&raw).unwrap()).unwrap();
    }

    #[test]
    fn diff_reports_verdict_and_judged_line_changes() {
        let left = Document::decode(RUN).unwrap();
        let mut right: Value = serde_json::from_slice(RUN).unwrap();
        right["status"] = json!("fail");
        right["exit_code"] = json!(1);
        let test = &mut right["run"]["tests"][0];
        test["status"] = json!("fail");
        test["judged_lines"][0]["line"] = json!("feature level 11_0");
        test["judged_lines"][0]["ok"] = json!(false);
        let right = Document::decode(&serde_json::to_vec(&right).unwrap()).unwrap();
        let delta = serde_json::to_string(&diff(&left, &right)).unwrap();
        assert!(
            delta.contains(r#""tests":[{"name":"d3d12-device","a":"pass","b":"fail"}]"#),
            "{delta}"
        );
        assert!(
            delta.contains(concat!(
                r#""judged":[{"name":"d3d12-device","#,
                r#""a":[{"line":"feature level 12_0","ok":true,"pattern":"feature level","reference_line":"feature level 12_0"}],"#,
                r#""b":[{"line":"feature level 11_0","ok":false,"pattern":"feature level","reference_line":"feature level 12_0"}]}]"#
            )),
            "{delta}"
        );
    }

    struct Scratch(PathBuf);

    impl Scratch {
        fn new(tag: &str) -> Self {
            let path = std::env::temp_dir().join(format!("rounds-result-{tag}-{}", std::process::id()));
            fs::create_dir(&path).unwrap();
            fs::create_dir(path.join("tmp")).unwrap();
            fs::create_dir_all(path.join("src/.git")).unwrap();
            Self(path)
        }
    }

    impl Drop for Scratch {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.0).unwrap();
        }
    }

    struct FakeBoard(PathBuf);

    fn slow_board_delay() {
        if std::env::var_os("PT34_POST_SLOW").is_some() {
            std::thread::sleep(Duration::from_millis(12));
        }
    }

    impl FakeBoard {
        fn entry(&self, name: &str) -> PathBuf {
            self.0.join("tmp/fake-board").join(name)
        }

        fn append(&self, name: &str, bytes: &[u8]) {
            let path = self.entry(name);
            let mut contents = match fs::read(&path) {
                Ok(contents) => contents,
                Err(err) if err.kind() == io::ErrorKind::NotFound => Vec::new(),
                Err(err) => panic!("read fake board entry: {err}"),
            };
            // Publish the fake board entry only when the full write has landed.
            // Retain duplicate bytes so the recovery test can detect repeated calls.
            contents.extend_from_slice(bytes);
            State::open(&self.0).unwrap().write(path, &contents).unwrap();
        }

        fn check(&self, doc: &Document) {
            assert_eq!(fs::read_to_string(self.entry("comment")).unwrap(), COMMENT);
            assert_eq!(
                fs::read(self.entry(&format!("result-{}.json", doc.job_id))).unwrap(),
                RUN
            );
        }
    }

    impl Board for FakeBoard {
        fn prove(&self, _: u32, step: PostStep) -> Result<(), Error> {
            if self.0.join("board-unavailable").exists() {
                return Err(step.failure("fake board unavailable", None));
            }
            Ok(())
        }

        fn contains(&self, card: u32, step: PostStep, expected: &str) -> Result<bool, Error> {
            assert_eq!(card, 476);
            match step {
                PostStep::Comment => match fs::read_to_string(self.entry("comment")) {
                    Ok(body) => Ok(body.lines().next() == Some(expected)),
                    Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(false),
                    Err(err) => Err(err.into()),
                },
                PostStep::Attachment => Ok(self.entry(expected).exists()),
            }
        }

        fn comment(&self, card: u32, body: &str) -> Result<(), Error> {
            assert_eq!(card, 476);
            slow_board_delay();
            self.append("comment", body.as_bytes());
            slow_board_delay();
            checkpoint("comment-landed");
            Ok(())
        }

        fn attach(&self, card: u32, name: &str, bytes: &[u8]) -> Result<(), Error> {
            assert_eq!(card, 476);
            if self.0.join("fail-attachment").exists() {
                return Err(PostStep::Attachment.failure("fake attachment failure", None));
            }
            slow_board_delay();
            self.append(name, bytes);
            slow_board_delay();
            checkpoint("attachment-landed");
            Ok(())
        }
    }

    fn checkpoint(point: &str) {
        if std::env::var("PT34_POST_STOP").as_deref() == Ok(point) {
            let root = PathBuf::from(std::env::var_os("PT34_POST_ROOT").unwrap());
            fs::write(root.join("ready"), point).unwrap();
            loop {
                std::thread::park();
            }
        }
    }

    pub(super) fn post_checkpoint(record: &PostRecord) {
        use PostState::{Done, Pending, Started};
        match (record.comment, record.attachment) {
            (Started, Pending) => checkpoint("comment-started"),
            (Done, Pending) => checkpoint("comment-done"),
            (Done, Started) => checkpoint("attachment-started"),
            (Done, Done) => checkpoint("attachment-done"),
            _ => {}
        }
    }

    #[test]
    fn dispatch_posts_the_saved_result_and_retries_without_changing_it() {
        let scratch = Scratch::new("dispatch-post");
        let state = State::open(&scratch.0).unwrap();
        let doc = Document::decode(RUN).unwrap();
        let path = state.path(format!("runs/{}/result.json", doc.job_id)).unwrap();
        state.write(&path, RUN).unwrap();
        let dispatch = || dispatch_post_with_board(&state, &doc.job_id, None, || Ok(FakeBoard(scratch.0.clone())));

        fs::write(scratch.0.join("fail-attachment"), "").unwrap();
        let err = dispatch().err().unwrap();
        assert_eq!(err.code, 4);
        assert!(matches!(err.detail, Some(ErrorDetail::External { step, .. }) if step == "post-attachment"));

        fs::remove_file(scratch.0.join("fail-attachment")).unwrap();
        let retried = dispatch().unwrap();
        assert_eq!(retried.comment, "already-present");
        assert_eq!(retried.attachment, "posted");
        assert_eq!(retried.attempts, 2);
        FakeBoard(scratch.0.clone()).check(&doc);
        assert_eq!(fs::read(path).unwrap(), RUN);
    }

    #[test]
    fn saved_run_verdicts_each_post_one_comment_and_attachment() {
        for verdict in ["pass", "fail"] {
            let scratch = Scratch::new(verdict);
            let state = State::open(&scratch.0).unwrap();
            let mut raw: Value = serde_json::from_slice(RUN).unwrap();
            if verdict == "fail" {
                raw["status"] = json!("fail");
                raw["exit_code"] = json!(1);
                raw["run"]["tests"][0]["status"] = json!("fail");
            }
            let bytes = serde_json::to_vec(&raw).unwrap();
            let doc = Document::decode(&bytes).unwrap();
            let path = state.path(format!("runs/{}/result.json", doc.job_id)).unwrap();
            state.write(&path, &bytes).unwrap();
            let board = || Ok(FakeBoard(scratch.0.clone()));
            let posted = dispatch_post_with_board(&state, &doc.job_id, None, board).unwrap();
            assert_eq!(posted.comment, "posted");
            assert_eq!(posted.attachment, "posted");
            let fake = board().unwrap();
            assert_eq!(
                fs::read_to_string(fake.entry("comment")).unwrap(),
                comment(&doc, &bytes).unwrap()
            );
            assert_eq!(
                fs::read(fake.entry(&format!("result-{}.json", doc.job_id))).unwrap(),
                bytes
            );
            assert_eq!(fs::read(path).unwrap(), bytes);
        }
    }

    #[test]
    fn serve_retry_waits_reconciles_and_expires() {
        let scratch = Scratch::new("serve-retry");
        let state = State::open(&scratch.0).unwrap();
        let doc = Document::decode(RUN).unwrap();
        let id = &doc.job_id;
        let path = state.path(format!("runs/{id}/result.json")).unwrap();
        state.write(&path, RUN).unwrap();
        let board = || Ok(FakeBoard(scratch.0.clone()));
        let failure = scratch.0.join("fail-attachment");
        fs::write(&failure, "").unwrap();
        assert_eq!(dispatch_post_with_board(&state, id, None, board).err().unwrap().code, 4);
        fs::remove_file(failure).unwrap();

        let now = SystemTime::now();
        // A missing lock entry must not reset the clock of an attempted post.
        fs::remove_file(state.path(format!("state/locks/post-{id}.lock")).unwrap()).unwrap();
        let fake = board().unwrap();
        let attachment = fake.entry(&format!("result-{id}.json"));
        retry_post(&state, id, now, board).unwrap();
        assert!(!attachment.exists());

        let held = post_lock(&state, id, Duration::ZERO).unwrap();
        retry_post(&state, id, now + RETRY_INTERVAL, board).unwrap();
        drop(held);
        assert!(!attachment.exists());

        // The attachment landed despite the first attempt reporting failure.
        fake.append(&format!("result-{id}.json"), RUN);
        let expired_at = now + Duration::from_secs(25 * 60 * 60);
        let (expired, timing) = retry_state(&state, id, expired_at).unwrap();
        assert!(timing == Retry::Expired);
        retry_post(&state, id, expired_at, || -> Result<FakeBoard, Error> {
            panic!("expired post loaded the board")
        })
        .unwrap();
        assert_eq!(expired.attempts, 1);
        retry_post(&state, id, now + RETRY_INTERVAL, board).unwrap();
        assert_eq!(retry_state(&state, id, now + RETRY_INTERVAL).unwrap().0.attempts, 2);
        fake.check(&doc);
        assert_eq!(fs::read(path).unwrap(), RUN);
    }

    #[test]
    fn attempted_legacy_post_with_lost_lock_expires() {
        check_attempted_legacy_post_expires("legacy-lock-loss", false);
    }

    #[test]
    fn attempted_legacy_post_with_recreated_lock_expires() {
        check_attempted_legacy_post_expires("legacy-lock-recreated", true);
    }

    fn check_attempted_legacy_post_expires(name: &str, recreate_lock: bool) {
        let scratch = Scratch::new(name);
        let state = State::open(&scratch.0).unwrap();
        let doc = Document::decode(RUN).unwrap();
        let id = &doc.job_id;
        state.write(format!("runs/{id}/result.json"), RUN).unwrap();
        let mut record = PostRecord::pending(&doc, 476, RUN);
        record.attempts = 1;
        record.comment = PostState::Started;
        let record_path = state.path(format!("state/posts/{id}.json")).unwrap();
        state.json(&record_path, &record).unwrap();
        let lock_path = state.path(format!("state/locks/post-{id}.lock")).unwrap();
        assert!(!lock_path.exists());
        if recreate_lock {
            // GC can leave a newly created lock behind before the retry runs.
            drop(post_lock(&state, id, Duration::ZERO).unwrap());
            assert!(lock_path.exists());
        }
        let now = SystemTime::now();
        fs::File::open(record_path)
            .unwrap()
            .set_modified(now - Duration::from_secs(25 * 60 * 60))
            .unwrap();

        let board = || Ok(FakeBoard(scratch.0.clone()));
        retry_post(&state, id, now, board).unwrap();
        assert!(
            !board().unwrap().entry("comment").exists(),
            "a 25-hour-old legacy post dispatched again (lock recreated before retry: {recreate_lock})"
        );
        let (saved, timing) = retry_state(&state, id, now).unwrap();
        assert_eq!(saved.attempts, 1);
        assert!(timing == Retry::Expired);
    }

    #[test]
    fn unavailable_board_leaves_result_and_retry_record() {
        let scratch = Scratch::new("board-unavailable");
        let state = State::open(&scratch.0).unwrap();
        let doc = Document::decode(RUN).unwrap();
        let path = state.path(format!("runs/{}/result.json", doc.job_id)).unwrap();
        state.write(&path, RUN).unwrap();
        fs::write(scratch.0.join("board-unavailable"), "").unwrap();
        let board = || Ok(FakeBoard(scratch.0.clone()));
        assert_eq!(
            dispatch_post_with_board(&state, &doc.job_id, None, board)
                .err()
                .unwrap()
                .code,
            4
        );
        let (record, _) = retry_state(&state, &doc.job_id, SystemTime::now()).unwrap();
        assert_eq!(record.last_error.as_deref(), Some("fake board unavailable"));
        assert!(record.comment == PostState::Started && record.attachment == PostState::Pending);
        assert_eq!(fs::read(path).unwrap(), RUN);
    }

    #[test]
    fn dispatch_rejects_a_mismatched_result_before_loading_the_board() {
        let scratch = Scratch::new("dispatch-wrong-id");
        let state = State::open(&scratch.0).unwrap();
        let id = "run-20261203T233000Z-00000002";
        let path = state.path(format!("runs/{id}/result.json")).unwrap();
        state.write(path, RUN).unwrap();

        let err = dispatch_post_with_board(&state, id, None, || -> Result<FakeBoard, Error> {
            panic!("board loaded for the wrong result")
        })
        .err()
        .unwrap();
        assert_eq!(err.code, 3);
        assert_eq!(err.reason, "result job ID disagrees with its directory");
        assert!(!state.tmp().join("state/posts").exists());
    }

    #[test]
    fn post_writes_exact_template_and_attaches_original_bytes() {
        let scratch = Scratch::new("post");
        let state = State::open(&scratch.0).unwrap();
        let board = FakeBoard(scratch.0.clone());
        let doc = Document::decode(RUN).unwrap();
        let posted = post(&state, &board, &doc, None, RUN).unwrap();
        assert_eq!(posted.comment, "posted");
        assert_eq!(posted.attachment, "posted");
        assert_eq!(posted.attempts, 1);
        let repeated = post(&state, &board, &doc, None, RUN).unwrap();
        assert_eq!(repeated.comment, "already-present");
        assert_eq!(repeated.attachment, "already-present");
        assert_eq!(repeated.attempts, 1);
        board.check(&doc);
        assert_eq!(post(&state, &board, &doc, None, b"wrong bytes").err().unwrap().code, 70);
    }

    #[test]
    fn partial_post_retries_only_attachment() {
        let scratch = Scratch::new("partial");
        let state = State::open(&scratch.0).unwrap();
        let board = FakeBoard(scratch.0.clone());
        let doc = Document::decode(RUN).unwrap();
        let failure = scratch.0.join("fail-attachment");
        fs::write(&failure, "").unwrap();
        let err = post(&state, &board, &doc, None, RUN).err().unwrap();
        assert_eq!(err.code, 4);
        assert!(matches!(err.detail, Some(ErrorDetail::External { step, .. }) if step == "post-attachment"));
        fs::remove_file(failure).unwrap();
        let retry = post(&state, &board, &doc, None, RUN).unwrap();
        assert_eq!(retry.comment, "already-present");
        assert_eq!(retry.attachment, "posted");
        assert_eq!(retry.attempts, 2);
        board.check(&doc);
    }

    #[test]
    fn post_child() {
        let Some(root) = std::env::var_os("PT34_POST_ROOT") else {
            return;
        };
        let root = PathBuf::from(root);
        let state = State::open(&root).unwrap();
        let doc = Document::decode(RUN).unwrap();
        post(&state, &FakeBoard(root), &doc, None, RUN).unwrap();
    }

    #[test]
    fn post_recovers_after_kill_at_each_boundary() {
        use std::time::Instant;

        for point in [
            "comment-started",
            "comment-landed",
            "comment-done",
            "attachment-started",
            "attachment-landed",
            "attachment-done",
        ] {
            let scratch = Scratch::new(point);
            let mut child = Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "result::tests::post_child"])
                .env("PT34_POST_ROOT", &scratch.0)
                .env("PT34_POST_STOP", point)
                .spawn()
                .unwrap();
            let start = Instant::now();
            let ready = scratch.0.join("ready");
            while !ready.exists() && start.elapsed() < Duration::from_secs(5) {
                if child.try_wait().unwrap().is_some() {
                    break;
                }
                std::thread::sleep(Duration::from_millis(10));
            }
            let killed = child.kill();
            let status = child.wait().unwrap();
            assert!(ready.exists(), "child did not reach {point}: {status}");
            killed.unwrap();
            let state = State::open(&scratch.0).unwrap();
            let board = FakeBoard(scratch.0.clone());
            let doc = Document::decode(RUN).unwrap();
            let retry = post(&state, &board, &doc, None, RUN).unwrap();
            assert_eq!(
                retry.comment,
                if point == "comment-started" {
                    "posted"
                } else {
                    "already-present"
                },
                "{point}"
            );
            assert_eq!(
                retry.attachment,
                if point.starts_with("attachment-") && point != "attachment-started" {
                    "already-present"
                } else {
                    "posted"
                },
                "{point}"
            );
            board.check(&doc);
        }
    }

    #[test]
    fn post_recovers_after_random_kills_with_slow_board() {
        let mut seed = 0x1345_2657_u32;
        let doc = Document::decode(RUN).unwrap();
        for index in 0..120 {
            seed = seed.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
            let scratch = Scratch::new(&format!("random-kill-{index}"));
            let state = State::open(&scratch.0).unwrap();
            let board = FakeBoard(scratch.0.clone());
            let mut child = Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "result::tests::post_child"])
                .env("PT34_POST_ROOT", &scratch.0)
                .env("PT34_POST_SLOW", "1")
                .stdout(std::process::Stdio::null())
                .spawn()
                .unwrap();
            std::thread::sleep(Duration::from_millis(u64::from(seed % 48)));
            if child.try_wait().unwrap().is_none() {
                child.kill().unwrap();
            }
            child.wait().unwrap();
            post(&state, &board, &doc, None, RUN).unwrap();
            board.check(&doc);
        }
    }

    #[test]
    fn post_lock_is_per_job_and_reports_the_design_timeout() {
        let scratch = Scratch::new("post-lock");
        let state = State::open(&scratch.0).unwrap();
        let doc = Document::decode(RUN).unwrap();
        let lock = state.lock(&format!("post-{}", doc.job_id), Duration::ZERO).unwrap();
        let err = post_lock(&state, &doc.job_id, Duration::from_millis(20)).unwrap_err();
        assert_eq!(err.code, 4);
        assert_eq!(POST_LOCK_WAIT.as_secs(), 240);
        assert!(
            matches!(err.detail, Some(ErrorDetail::External { step, timeout_s: Some(240) }) if step == "post-lock")
        );
        assert!(post_lock(&state, "run-20261203T233000Z-00000002", Duration::ZERO).is_ok());
        drop(lock);
        assert!(post_lock(&state, &doc.job_id, Duration::ZERO).is_ok());
    }

    #[test]
    fn gate_reader_accepts_not_run_and_infra_with_null_logs() {
        let mut raw: Value = serde_json::from_slice(GATE).unwrap();
        raw["status"] = json!("infra");
        raw["exit_code"] = json!(4);
        let mut suite = raw["gate"]["suites"][0].clone();
        suite["status"] = json!("infra");
        suite["log"] = Value::Null;
        raw["gate"]["suites"][0] = suite.clone();
        suite["name"] = json!("later");
        suite["status"] = json!("not-run");
        suite["duration_ms"] = json!(0);
        suite["cases"] = Value::Null;
        raw["gate"]["suites"].as_array_mut().unwrap().push(suite);
        decode_value(&raw).unwrap();
        for status in ["pass", "fail"] {
            let mut invalid = raw.clone();
            invalid["gate"]["suites"][0]["status"] = json!(status);
            assert!(
                decode_value(&invalid)
                    .unwrap_err()
                    .to_string()
                    .contains("suite log disagrees with suite status"),
                "{status} suite accepted without its log"
            );
        }
        raw["gate"]["suites"][1]["log"] = json!({"path": "log.txt", "sha256": "fixture"});
        assert!(decode_value(&raw).is_err());
    }

    #[test]
    fn base_reader_requires_v74_fields_and_types() {
        let mut raw: Value = serde_json::from_slice(GATE).unwrap();
        raw["kind"] = json!("base");
        raw["job_id"] = json!("base-20261203T233000Z-00000001");
        raw["status"] = json!("fail");
        raw["exit_code"] = json!(1);
        raw.as_object_mut().unwrap().remove("gate");
        raw["base"] = json!({
            "base_id": null, "recipe": "fixture", "recipe_sha256": "fixture",
            "components": null,
            "gate": {"result": "fail", "ts": "fixture", "detail": {"pins": []}, "mismatches": []}
        });
        decode_value(&raw).unwrap();
        raw["base"]["gate"]["result"] = json!("unknown");
        assert!(decode_value(&raw).is_err());
        raw["base"]["gate"] = Value::Null;
        raw["base"]["recipe"] = json!({});
        assert!(decode_value(&raw).is_err());
        raw["base"]["recipe"] = json!("fixture");
        raw["base"].as_object_mut().unwrap().remove("components");
        assert!(decode_value(&raw).is_err());
    }

    #[test]
    fn base_registry_type_is_required_and_nullable() {
        let mut raw = json!({"hive": "HKLM", "key": "fixture", "name": "pin", "type": null, "value": null});
        serde_json::from_value::<rounds_core::base::RegistryObservation>(raw.clone()).unwrap();
        raw.as_object_mut().unwrap().remove("type");
        let err = serde_json::from_value::<rounds_core::base::RegistryObservation>(raw).unwrap_err();
        assert!(err.to_string().contains("missing field `type`"));
    }

    #[test]
    fn passing_run_refuses_a_matching_binary_without_path_or_digest() {
        for field in ["guest_path", "sha256"] {
            let mut raw: Value = serde_json::from_slice(RUN).unwrap();
            assert_eq!(raw["binding"]["binaries"][0]["match"], true);
            raw["binding"]["binaries"][0][field] = Value::Null;
            let err = decode_value(&raw).unwrap_err();
            assert_eq!(err.to_string(), "run status disagrees with verdicts or binding");
        }
    }

    #[test]
    fn binding_reader_accepts_nullable_paths_and_digests() {
        let mut raw: Value = serde_json::from_slice(RUN).unwrap();
        raw["status"] = json!("invalid");
        raw["exit_code"] = json!(3);
        raw["binding"]["driver_store_path"] = Value::Null;
        raw["binding"]["binaries"][0]["guest_path"] = Value::Null;
        raw["binding"]["binaries"][0]["sha256"] = Value::Null;
        raw["binding"]["binaries"][0]["match"] = json!(false);
        decode_value(&raw).unwrap();
        raw["binding"]["binaries"][0]
            .as_object_mut()
            .unwrap()
            .remove("guest_path");
        assert!(decode_value(&raw).is_err());
    }

    #[test]
    fn post_record_reader_accepts_unknown_fields_and_refuses_invalid_fields() {
        let mut raw = json!({
            "schema": "rounds.post/1", "job_id": "job", "card": 476, "result_sha256": "digest",
            "comment": "pending", "attachment": "started", "attempts": 1, "last_error": null,
            "updated_utc": "now", "future": {"field": true}
        });
        assert!(serde_json::from_value::<PostRecord>(raw.clone()).is_ok());
        raw.as_object_mut().unwrap().remove("last_error");
        assert!(serde_json::from_value::<PostRecord>(raw.clone()).is_err());
        raw["last_error"] = Value::Null;
        raw["comment"] = json!("unknown");
        assert!(serde_json::from_value::<PostRecord>(raw).is_err());
    }

    fn decode_value(raw: &Value) -> std::io::Result<Document> {
        Document::decode(&serde_json::to_vec(raw).unwrap())
    }

    #[test]
    fn post_config_compares_root_identity() {
        let scratch = Scratch::new("root-identity");
        let binary = scratch.0.join("tmp/tool/test/rounds");
        let alias = scratch.0.join("alias");
        std::os::unix::fs::symlink(&scratch.0, &alias).unwrap();
        assert_eq!(
            post_config(&alias, &binary).unwrap(),
            binary.with_file_name("config/rounds.toml")
        );
        let rehearsal = scratch.0.join("tmp/rehearsal/child");
        fs::create_dir_all(&rehearsal).unwrap();
        fs::remove_file(&alias).unwrap();
        std::os::unix::fs::symlink(rehearsal, &alias).unwrap();
        assert_eq!(
            post_config(&alias, &binary).unwrap_err().reason,
            "rehearsal root: result post is off"
        );
    }

    #[test]
    fn post_honours_the_job_lock() {
        let scratch = Scratch::new("held-post");
        let state = State::open(&scratch.0).unwrap();
        let board = FakeBoard(scratch.0.clone());
        let doc = Document::decode(RUN).unwrap();
        let _held = post_lock(&state, &doc.job_id, Duration::ZERO).unwrap();
        let refused = post_with_wait(&state, &board, &doc, None, RUN, Duration::from_millis(20))
            .err()
            .unwrap();
        assert_eq!(refused.code, 4);
        assert!(
            matches!(refused.detail, Some(ErrorDetail::External { step, timeout_s: Some(240) }) if step == "post-lock")
        );
        assert!(!state.tmp().join("state/posts").exists());
    }

    #[test]
    fn build_reader_accepts_null_artifact_and_reserves_empty_block_for_infra() {
        let mut raw: Value = serde_json::from_slice(BUILD).unwrap();
        raw["status"] = json!("fail");
        raw["exit_code"] = json!(1);
        raw["build"] = json!({"artifact": null, "repro": null, "compare": null, "compare_unmatched": null});
        decode_value(&raw).unwrap();
        raw["build"]["compare"] = json!([]);
        raw["status"] = json!("pass");
        raw["exit_code"] = json!(0);
        decode_value(&raw).unwrap();
        raw["build"] = json!({});
        assert!(decode_value(&raw).is_err());
        raw["status"] = json!("infra");
        raw["exit_code"] = json!(4);
        decode_value(&raw).unwrap();
    }

    #[test]
    fn binding_mismatch_requires_invalid_unless_quarantined() {
        for pointer in ["/binding/binaries/0/match", "/binding/base_recorded", "/binding/tree"] {
            let mut raw: Value = serde_json::from_slice(RUN).unwrap();
            *raw.pointer_mut(pointer).unwrap() = if pointer.ends_with("tree") {
                json!("other")
            } else {
                json!(false)
            };
            assert!(
                decode_value(&raw)
                    .unwrap_err()
                    .to_string()
                    .contains("verdicts or binding")
            );
            raw["status"] = json!("invalid");
            raw["exit_code"] = json!(3);
            decode_value(&raw).unwrap();
            raw["status"] = json!("quarantined");
            raw["exit_code"] = json!(5);
            raw["run"]["tests"][0]["status"] = json!("quarantined");
            decode_value(&raw).unwrap();
        }
    }

    #[test]
    fn quarantined_run_accepts_passing_tests_with_bad_binding() {
        let mut raw: Value = serde_json::from_slice(RUN).unwrap();
        raw["status"] = json!("quarantined");
        raw["exit_code"] = json!(5);
        raw["binding"]["binaries"][0]["match"] = json!(false);
        decode_value(&raw).unwrap();
    }

    #[test]
    fn invalid_run_rejects_quarantined_test_with_bad_binding() {
        let mut raw: Value = serde_json::from_slice(RUN).unwrap();
        raw["status"] = json!("invalid");
        raw["exit_code"] = json!(3);
        raw["run"]["tests"][0]["status"] = json!("quarantined");
        raw["binding"]["binaries"][0]["match"] = json!(false);
        assert_eq!(
            decode_value(&raw).unwrap_err().to_string(),
            "run status disagrees with verdicts or binding"
        );
    }

    #[test]
    fn invalid_run_rejects_passing_tests_with_clean_binding() {
        let mut raw: Value = serde_json::from_slice(RUN).unwrap();
        raw["status"] = json!("invalid");
        raw["exit_code"] = json!(3);
        assert_eq!(
            decode_value(&raw).unwrap_err().to_string(),
            "run status disagrees with verdicts or binding"
        );
    }

    #[test]
    fn r11_zero_infra_events_line() {
        let gate = Document::decode(GATE).unwrap();
        assert_eq!(comment(&gate, GATE).unwrap().lines().nth(1), Some("infra: 0 events"));
    }

    #[test]
    fn r11_gate_toolchain_check_and_skip_reason() {
        let mut raw: Value = serde_json::from_slice(GATE).unwrap();
        raw["gate"]["toolchain_check"] = json!({
            "driver": {"digest": null, "status": "absent", "failures": []},
            "rust": {"digest": "rust-1.100.0", "status": "verified", "failures": []}
        });
        raw["gate"]["suites"][0]["status"] = json!("skipped-missing");
        raw["gate"]["suites"][0]["skip_reason"] = json!("no-driver-toolchain");
        raw["status"] = json!("fail");
        raw["exit_code"] = json!(1);
        decode_value(&raw).unwrap();
    }

    #[test]
    fn r11_infra_kinds_toolchain_unverified_and_ringlog_failed() {
        let mut raw: Value = serde_json::from_slice(RUN).unwrap();
        for kind in ["toolchain-unverified", "ringlog-failed"] {
            raw["infra_events"][0]["kind"] = json!(kind);
            decode_value(&raw).unwrap();
        }
    }

    #[test]
    fn r11_build_repro_outcome_fields() {
        let mut raw: Value = serde_json::from_slice(BUILD).unwrap();
        raw["build"]["repro"] = json!({
            "checked": true, "identical": false, "outcome": "different", "reason": "rsds",
            "reason_detail": "fixture",
            "differences": [{"path":"test.sys","sha256_a":null,"sha256_b":null,
                "unsigned_sha256_a":null,"unsigned_sha256_b":null,"masked":false,
                "masked_sha256_a":null,"masked_sha256_b":null}]
        });
        raw["build"]["compare_unmatched"] = Value::Null;
        decode_value(&raw).unwrap();
    }

    #[test]
    fn r11_build_cache_hit_null_admission() {
        let mut raw: Value = serde_json::from_slice(BUILD).unwrap();
        raw["build"]["artifact"]["reused"] = json!(true);
        raw["build"]["repro"] = Value::Null;
        raw["build"]["compare"] = Value::Null;
        for key in ["cpu_percent", "mem_percent", "mem_available_gib", "free_gib"] {
            raw["admission"][key] = Value::Null;
        }
        decode_value(&raw).unwrap();
        raw["build"]["artifact"]["reused"] = json!(false);
        assert!(decode_value(&raw).is_err());
    }

    #[test]
    fn r11_diff_headers_and_equal_binding_null() {
        let doc = Document::decode(RUN).unwrap();
        let output = serde_json::to_value(diff(&doc, &doc)).unwrap();
        assert_eq!(output["a"], json!({"job_id":doc.job_id,"kind":"run","status":"pass"}));
        assert_eq!(output["a"], output["b"]);
        assert!(output["binding"].is_null());
    }
}
