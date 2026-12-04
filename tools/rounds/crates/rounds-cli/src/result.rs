use crate::local::{error, json_output};
use rounds_core::exchange::{process, stdin_digest};
use rounds_core::job::ShownResult;
use rounds_core::result::{Document, ReferenceKind, Role, job_id_kind};
use rounds_core::state::{Op, State, utc_now};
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
use std::time::Duration;

pub const USAGE: &str = "rounds result show <job>\nrounds result diff <job-a> <job-b>\nrounds result post <job> [--card <card>]\nrounds result verify <job>";

pub enum Action<'a> {
    Show(&'a str),
    Diff(&'a str, &'a str),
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
        (Some("show"), []) => Ok(Action::Show(id)),
        (Some("diff"), [other]) => Ok(Action::Diff(
            id,
            parse_id(other).ok_or_else(|| error(64, "invalid job ID"))?,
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

fn read(state: &State, id: &str) -> Result<(PathBuf, Vec<u8>), Error> {
    let path = state.path(format!("runs/{id}/result.json"))?;
    let bytes = fs::read(&path)?;
    Ok((path, bytes))
}

fn decode(id: &str, bytes: &[u8]) -> Result<Document, Error> {
    let document = Document::decode(bytes).map_err(|err| error(3, err.to_string()))?;
    if document.job_id != id {
        return Err(error(3, "result job ID disagrees with its directory"));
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
    match rounds_core::job::show_result(state, id) {
        Ok(ShownResult::Pending { state: status, .. }) => Ok(Some(status)),
        Ok(ShownResult::Complete(_)) => Ok(None),
        Err(err)
            if err.code == 2
                && state
                    .ledger()?
                    .latest()
                    .get(&("run".into(), id.into()))
                    .is_some_and(|event| event.op == Op::Removed) =>
        {
            Err(error(2, "removed by gc; see the card comment"))
        }
        Err(err) => Err(err),
    }
}

fn show(state: &State, id: &str, json: bool) -> Result<(String, u8), Error> {
    if let Some(status) = job_state(state, id)? {
        return pending(id, status, json);
    }
    let (_, bytes) = read(state, id)?;
    let mut doc = decode(id, &bytes)?;
    let output = if json {
        annotate_ancestor(state, &mut doc, "HEAD");
        json_output(&doc)?
    } else {
        format!("{}: {}\n", doc.job_id, doc.summary)
    };
    Ok((output, doc.exit_code))
}

fn annotate_ancestor(state: &State, doc: &mut Document, candidate: &str) {
    let (Some(binding), Some(commit)) = (&mut doc.binding, &doc.inputs.commit) else {
        return;
    };
    let Some(binding) = binding.as_object_mut() else {
        return;
    };
    let oid = |text: &str| text.len() == 40 && text.bytes().all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f'));
    if !oid(commit) || (candidate != "HEAD" && !oid(candidate)) {
        return;
    }
    let repo = state.tmp().with_file_name("src");
    let argv = ["git", "merge-base", "--is-ancestor", commit, candidate];
    let mut command = Command::new(argv[0]);
    command.current_dir(repo).args(&argv[1..]);
    let exchange = process::run(
        command,
        argv.iter().map(ToString::to_string).collect(),
        b"",
        Duration::from_secs(30),
    );
    let value = match exchange.ok().and_then(|exchange| exchange.exit) {
        Some(0) => Some(true),
        Some(1) => Some(false),
        // A retained result may outlive its commit or be read in a rehearsal.
        _ => None,
    };
    binding.insert("tree_is_ancestor_of_candidate".into(), json!(value));
}

pub fn execute(state: &State, root: &Path, role: Role, action: Action<'_>, json: bool) -> Result<(String, u8), Error> {
    match action {
        Action::Show(id) => show(state, id, json),
        Action::Diff(a, b) => {
            let mut left = read_diff_result(state, a)?;
            let right = read_diff_result(state, b)?;
            if left.kind != right.kind {
                return Err(error(2, "cannot diff results of different kinds"));
            }
            if left.binding != right.binding
                && let Some(candidate) = &right.inputs.commit
            {
                annotate_ancestor(state, &mut left, candidate);
            }
            Ok((json_output(&diff(&left, &right))?, 0))
        }
        Action::Verify(id) => {
            let found = read(state, id);
            if found.as_ref().is_err_and(|err| err.code == 2)
                && let Some(status) = job_state(state, id)?
            {
                return pending(id, status, json);
            }
            let verified = (|| {
                let (path, bytes) = found?;
                let doc = decode(id, &bytes)?;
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
            let executable = std::env::current_exe()?.canonicalize()?;
            let config = post_config(root, &executable)?;
            let (_, bytes) = read(state, id)?;
            let doc = decode(id, &bytes).map_err(|err| {
                if serde_json::from_slice::<Document>(&bytes)
                    .is_ok_and(|doc| doc.kind == "run" && doc.binding.is_none())
                {
                    error(2, "run result is missing binding")
                } else {
                    err
                }
            })?;
            let board = T3Board::load(&config)?;
            Ok((json_output(&post(state, &board, &doc, card, &bytes)?)?, 0))
        }
    }
}

fn read_diff_result(state: &State, id: &str) -> Result<Document, Error> {
    match read(state, id) {
        Ok((_, bytes)) => decode(id, &bytes),
        Err(err) if err.code == 2 => match job_state(state, id)? {
            Some(status) => Err(error(2, format!("job {id} is {status}"))),
            None => decode(id, &read(state, id)?.1),
        },
        Err(err) => Err(err),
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
    binding: Value,
    judged: Vec<DiffEntry<'a>>,
    exit_code: u8,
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
    ResultDiff {
        schema: "rounds.result-diff/1",
        a: a.into(),
        b: b.into(),
        tests: verdicts,
        binding: if a.binding == b.binding {
            Value::Null
        } else {
            json!({"a": a.binding, "b": b.binding})
        },
        judged,
        exit_code: 0,
    }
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
    if own_root != root {
        return Err(error(2, "result posting is disabled in rehearsal"));
    }
    Ok(executable.with_file_name("config").join("rounds.toml"))
}

trait Board {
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

#[derive(Clone, Copy, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "lowercase")]
enum PostState {
    Pending,
    Started,
    Done,
}

#[derive(Deserialize, Serialize)]
struct PostRecord {
    schema: String,
    job_id: String,
    card: u32,
    result_sha256: String,
    comment: PostState,
    attachment: PostState,
    attempts: u64,
    last_error: Option<String>,
    updated_utc: String,
}

impl PostRecord {
    fn save(&mut self, state: &State, path: &Path) -> Result<(), Error> {
        self.updated_utc = utc_now();
        state.write(path, json_output(self)?.as_bytes())?;
        #[cfg(test)]
        tests::post_checkpoint(self);
        Ok(())
    }

    fn step(&mut self, step: PostStep) -> &mut PostState {
        match step {
            PostStep::Comment => &mut self.comment,
            PostStep::Attachment => &mut self.attachment,
        }
    }
}

#[derive(Serialize)]
struct Posted<'a> {
    schema: &'static str,
    job_id: &'a str,
    card: u32,
    comment: &'static str,
    attachment: &'static str,
    attempts: u64,
    exit_code: u8,
}

fn post<'a>(
    state: &State,
    board: &impl Board,
    doc: &'a Document,
    card: Option<u32>,
    bytes: &[u8],
) -> Result<Posted<'a>, Error> {
    let path = state.path(format!("state/posts/{}.json", doc.job_id))?;
    let _lock = state.lock(&format!("post-{}", doc.job_id), Duration::from_secs(240))?;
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
        Err(err) if err.kind() == io::ErrorKind::NotFound => PostRecord {
            schema: "rounds.post/1".into(),
            job_id: doc.job_id.clone(),
            card: card.or(doc.caller.card).ok_or_else(|| error(2, "result has no card"))?,
            result_sha256: hash,
            comment: PostState::Pending,
            attachment: PostState::Pending,
            attempts: 0,
            last_error: None,
            updated_utc: String::new(),
        },
        Err(err) => return Err(err.into()),
    };
    let body = comment(doc, bytes)?;
    let name = format!("result-{}.json", doc.job_id);
    let mut outcomes = ["already-present"; 2];
    if record.comment != PostState::Done || record.attachment != PostState::Done {
        record.attempts += 1;
    }
    for (index, step) in [PostStep::Comment, PostStep::Attachment].into_iter().enumerate() {
        let previous = *record.step(step);
        if previous == PostState::Done {
            continue;
        }
        *record.step(step) = PostState::Started;
        record.save(state, &path)?;
        let result = (|| {
            let expected = match step {
                PostStep::Comment => body.lines().next().expect("comment has a header"),
                PostStep::Attachment => &name,
            };
            if previous == PostState::Started && board.contains(record.card, step, expected)? {
                return Ok("already-present");
            }
            match step {
                PostStep::Comment => board.comment(record.card, &body)?,
                PostStep::Attachment => board.attach(record.card, &name, bytes)?,
            }
            Ok("posted")
        })();
        match result {
            Ok(outcome) => {
                *record.step(step) = PostState::Done;
                record.last_error = None;
                record.save(state, &path)?;
                outcomes[index] = outcome;
            }
            Err(err) => {
                let err: Error = err;
                record.last_error = Some(err.reason.clone());
                record.save(state, &path)?;
                return Err(err);
            }
        }
    }
    Ok(Posted {
        schema: "rounds.result-post/1",
        job_id: &doc.job_id,
        card: record.card,
        comment: outcomes[0],
        attachment: outcomes[1],
        attempts: record.attempts,
        exit_code: 0,
    })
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
        let binding = doc.binding_block().map_err(|err| error(2, err.to_string()))?;
        let run = doc.run_block()?;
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
    board: T3Board,
}

#[derive(Deserialize)]
struct T3Board {
    t3kb: PathBuf,
    board: String,
    thread_id: String,
    cwd: PathBuf,
    agent: String,
}

impl T3Board {
    fn load(config: &Path) -> Result<Self, Error> {
        let actual = config
            .canonicalize()
            .map_err(|err| error(2, format!("{}: {err}", config.display())))?;
        if actual != config {
            return Err(error(2, "result post requires its own installed config"));
        }
        let source = fs::read_to_string(config).map_err(|err| error(2, format!("{}: {err}", config.display())))?;
        let site: Site = toml::from_str(&source).map_err(|err| error(2, err.to_string()))?;
        if site.board.board != "thread" || site.board.thread_id.trim().is_empty() {
            return Err(error(2, "result post requires a thread board with a thread ID"));
        }
        Ok(site.board)
    }

    fn call(&self, step: PostStep, tool: &str, card: u32, args: &[String], stdin: &[u8]) -> Result<Value, Error> {
        let mut command = Command::new(&self.t3kb);
        command
            .env_clear()
            .envs(std::env::var_os("HOME").map(|home| ("HOME", home)))
            .env("PATH", "/usr/local/bin:/usr/bin:/bin")
            .env("T3_KB_THREAD", &self.thread_id)
            .arg(tool)
            .arg(format!("card={card}"))
            .arg(format!("board={}", self.board))
            .arg(format!("thread_id={}", self.thread_id))
            .arg(format!("cwd={}", self.cwd.display()))
            .arg(format!("agent={}", self.agent))
            .args(args);
        let response = process::run(command, vec![tool.into()], stdin, Duration::from_secs(60))
            .map_err(|err| step.failure(err.to_string(), (err.kind() == io::ErrorKind::TimedOut).then_some(60)))?;
        let value = serde_json::from_str::<Value>(response.stdout.as_deref().unwrap_or_default());
        if let Ok(value) = value
            && response.exit == Some(0)
            && value.is_object()
            && value["isError"] != Value::Bool(true)
            && value.get("error").is_none()
        {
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
}

impl Board for T3Board {
    fn contains(&self, card: u32, step: PostStep, expected: &str) -> Result<bool, Error> {
        let response = self.call(step, "kb_get_card", card, &[], b"")?;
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
        Ok(found)
    }

    fn comment(&self, card: u32, body: &str) -> Result<(), Error> {
        self.call(PostStep::Comment, "kb_comment", card, &[format!("body={body}")], b"")?;
        Ok(())
    }

    fn attach(&self, card: u32, name: &str, bytes: &[u8]) -> Result<(), Error> {
        self.call(
            PostStep::Attachment,
            "kb_attach",
            card,
            &["kind=text".into(), format!("name={name}"), "content=@/dev/stdin".into()],
            bytes,
        )?;
        Ok(())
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

    impl FakeBoard {
        fn append(&self, path: &str, bytes: &[u8]) {
            use std::io::Write;
            fs::OpenOptions::new()
                .create(true)
                .append(true)
                .open(self.0.join(path))
                .unwrap()
                .write_all(bytes)
                .unwrap();
        }

        fn check(&self, doc: &Document) {
            assert_eq!(fs::read_to_string(self.0.join("comment")).unwrap(), COMMENT);
            assert_eq!(
                fs::read(self.0.join(format!("result-{}.json", doc.job_id))).unwrap(),
                RUN
            );
        }
    }

    impl Board for FakeBoard {
        fn contains(&self, card: u32, step: PostStep, expected: &str) -> Result<bool, Error> {
            assert_eq!(card, 476);
            match step {
                PostStep::Comment => match fs::read_to_string(self.0.join("comment")) {
                    Ok(body) => Ok(body.lines().next() == Some(expected)),
                    Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(false),
                    Err(err) => Err(err.into()),
                },
                PostStep::Attachment => Ok(self.0.join(expected).exists()),
            }
        }

        fn comment(&self, card: u32, body: &str) -> Result<(), Error> {
            assert_eq!(card, 476);
            self.append("comment", body.as_bytes());
            checkpoint("comment-landed");
            Ok(())
        }

        fn attach(&self, card: u32, name: &str, bytes: &[u8]) -> Result<(), Error> {
            assert_eq!(card, 476);
            if self.0.join("fail-attachment").exists() {
                return Err(PostStep::Attachment.failure("fake attachment failure", None));
            }
            self.append(name, bytes);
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

    fn decode_value(raw: &Value) -> std::io::Result<Document> {
        Document::decode(&serde_json::to_vec(raw).unwrap())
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
