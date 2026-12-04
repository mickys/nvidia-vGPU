//! Tree classification and guest-run authorization (DESIGN §§4.7 and 6.7).

use crate::handoff::{self, Verdict, oid};
use crate::profile::RiskClass;
use crate::result::{Caller, Role};
use crate::state::{State, utc_now};
use crate::work::{Error, MIRROR, git, git_text, git_with_input};
use regex::Regex;
use serde::{Deserialize, Serialize};
use std::fs;
use std::io;
use std::ops::RangeInclusive;
use std::path::Path;
use std::process::Stdio;
use std::sync::LazyLock;

use RiskClass::{KernelSubmit, MemoryManagement, Restart, TestOnly, UserMode};

type Result<T> = std::result::Result<T, Error>;

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Map {
    schema: u32,
    classes: Vec<RiskClass>,
    high: Vec<RiskClass>,
    #[serde(rename = "rule")]
    rules: Vec<Rule>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Rule {
    paths: Vec<String>,
    functions: Option<Vec<String>>,
    class: RiskClass,
}

struct CompiledRule {
    paths: Vec<Regex>,
    functions: Option<Vec<Regex>>,
    class: RiskClass,
}

fn invalid() -> Error {
    Error::new(2, "invalid risk map")
}

fn glob(pattern: &str, path: bool) -> Result<Regex> {
    if pattern.is_empty() || (path && pattern.split('/').any(|part| matches!(part, "" | "." | ".."))) {
        return Err(invalid());
    }
    let mut regex = String::from(r"\A");
    let mut chars = pattern.chars().peekable();
    while let Some(ch) = chars.next() {
        if ch != '*' {
            regex.push_str(&regex::escape(&ch.to_string()));
        } else if path && chars.next_if_eq(&'*').is_some() {
            if chars.next_if_eq(&'/').is_some() {
                regex.push_str(r"(?:[^/]+/)*");
            } else {
                regex.push_str(r"(?s:.*)");
            }
        } else {
            regex.push_str(r"[^/]*");
        }
    }
    regex.push_str(r"\z");
    Regex::new(&regex).map_err(|_| invalid())
}

impl Map {
    fn parse(text: &str) -> Result<Vec<CompiledRule>> {
        let map: Self = toml::from_str(text).map_err(|e| Error::new(2, format!("invalid risk map: {e}")))?;
        if map.schema != 1
            || map.classes != [TestOnly, UserMode, MemoryManagement, Restart, KernelSubmit]
            || map.high != [MemoryManagement, Restart, KernelSubmit]
        {
            return Err(invalid());
        }
        let compile = |patterns: Vec<String>, path| {
            if patterns.is_empty() {
                return Err(invalid());
            }
            patterns.iter().map(|pattern| glob(pattern, path)).collect()
        };
        map.rules
            .into_iter()
            .map(|rule| {
                Ok(CompiledRule {
                    paths: compile(rule.paths, true)?,
                    functions: rule.functions.map(|patterns| compile(patterns, false)).transpose()?,
                    class: rule.class,
                })
            })
            .collect()
    }
}

fn tree(mirror: &Path, id: &str) -> Result<()> {
    let bad = || Error::new(2, format!("expected an exact tree ID: {id}"));
    if !oid(id) {
        return Err(bad());
    }
    let kind = git_with_input(
        mirror,
        ["cat-file", "--batch-check=%(objecttype)"],
        Stdio::piped(),
        Some(format!("{id}\n").into_bytes()),
    )?;
    if kind != b"tree\n" {
        return Err(bad());
    }
    Ok(())
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Override {
    tree: String,
    owner: String,
    reason: String,
    created_utc: String,
}

fn override_path(tree: &str) -> String {
    format!("state/overrides/{tree}.json")
}

/// Records an owner's decision for one tree. This record has no effect on merge reviews.
pub fn record_override(state: &State, caller: &Caller, id: &str, reason: &str) -> Result<()> {
    if caller.role != Role::Owner {
        return Err(Error::new(2, "review override requires the owner role"));
    }
    if reason.trim().is_empty() || caller.agent.trim().is_empty() {
        return Err(Error::new(2, "review override requires an owner identity and a reason"));
    }
    tree(&state.path(MIRROR)?, id)?;
    state.json(
        override_path(id),
        &Override {
            tree: id.into(),
            owner: caller.agent.clone(),
            reason: reason.into(),
            created_utc: utc_now(),
        },
    )?;
    Ok(())
}

/// Classifies the exact candidate and base trees for the selected profile, then checks
/// authorization for guest use. The caller supplies the risk of the resolved profile.
pub fn check_run_allowed(state: &State, candidate: &str, base: &str, profile: RiskClass) -> Result<RiskClass> {
    let risk = classify_for_run(state, candidate, base, profile)?;
    authorize(state, candidate, risk)?;
    Ok(risk)
}

pub fn classify_for_run(state: &State, candidate: &str, base: &str, profile: RiskClass) -> Result<RiskClass> {
    let exe = std::env::current_exe()?.canonicalize()?;
    let installed = exe.parent().ok_or_else(invalid)?;
    let tool = installed.parent().ok_or_else(invalid)?;
    if tool.file_name().is_none_or(|name| name != "tool")
        || tool.parent().and_then(Path::file_name).is_none_or(|name| name != "tmp")
    {
        return Err(Error::new(2, "guest risk check requires the installed tool"));
    }
    let rules = Map::parse(&fs::read_to_string(installed.join("config/risk.toml"))?)?;
    classify(&state.path(MIRROR)?, candidate, base, profile, &rules)
}

fn authorize(state: &State, id: &str, risk: RiskClass) -> Result<()> {
    if !risk.is_high() {
        return Ok(());
    }
    if handoff::reviews(state, id)?
        .iter()
        .any(|(_, review)| review.verdict == Verdict::Accepted)
    {
        return Ok(());
    }
    let path = state.path(override_path(id))?;
    match fs::File::open(path) {
        Ok(file) => {
            let record: Override = serde_json::from_reader(file).map_err(io::Error::other)?;
            if record.tree == id
                && !record.owner.trim().is_empty()
                && !record.reason.trim().is_empty()
                && !record.created_utc.is_empty()
            {
                return Ok(());
            }
        }
        Err(error) if error.kind() == io::ErrorKind::NotFound => {}
        Err(error) => return Err(error.into()),
    }
    Err(Error::new(
        2,
        format!(
            "{} tree {id} requires an accepted review or owner override before a guest run",
            risk.as_str()
        ),
    ))
}

fn classify(
    mirror: &Path,
    candidate: &str,
    base: &str,
    profile: RiskClass,
    rules: &[CompiledRule],
) -> Result<RiskClass> {
    tree(mirror, candidate)?;
    tree(mirror, base)?;
    let names = git(
        mirror,
        [
            "diff-tree",
            "-r",
            "--no-renames",
            "--no-commit-id",
            "--name-only",
            "-z",
            base,
            candidate,
        ],
    )?;
    let mut risk = profile;
    for name in names.split(|&byte| byte == 0).filter(|name| !name.is_empty()) {
        let path = std::str::from_utf8(name).map_err(|_| Error::new(2, "non-UTF-8 changed path in risk check"))?;
        let mut matched = None;
        let mut functions = Vec::new();
        for rule in rules
            .iter()
            .filter(|rule| rule.paths.iter().any(|glob| glob.is_match(path)))
        {
            if let Some(patterns) = &rule.functions {
                functions.push((patterns.as_slice(), rule.class));
            } else {
                matched = matched.max(Some(rule.class));
            }
        }
        if !functions.is_empty() {
            matched = matched.max(function_risk(mirror, base, candidate, path, &functions)?);
        }
        let default = if path == "windrivers2/src" || path.starts_with("windrivers2/src/") {
            KernelSubmit
        } else {
            TestOnly
        };
        risk = risk.max(matched.unwrap_or(default));
    }
    Ok(risk)
}

type FunctionRules<'a> = [(&'a [Regex], RiskClass)];

fn function_risk(
    mirror: &Path,
    base: &str,
    candidate: &str,
    path: &str,
    rules: &FunctionRules<'_>,
) -> Result<Option<RiskClass>> {
    let diff = git_text(
        mirror,
        [
            "--literal-pathspecs",
            "diff",
            "--no-ext-diff",
            "--no-textconv",
            "--no-color",
            "--no-renames",
            "--ignore-submodules=none",
            "--text",
            "--unified=0",
            base,
            candidate,
            "--",
            path,
        ],
    )?;
    let mut old = Vec::new();
    let mut new = Vec::new();
    for line in diff.lines().filter(|line| line.starts_with("@@ ")) {
        let mut header = line.split_ascii_whitespace().skip(1);
        for (prefix, ranges) in [('-', &mut old), ('+', &mut new)] {
            let range = header
                .next()
                .and_then(|part| part.strip_prefix(prefix))
                .ok_or_else(bad_hunk)?;
            let (start, count) = range.split_once(',').unwrap_or((range, "1"));
            let start: usize = start.parse().map_err(|_| bad_hunk())?;
            let count: usize = count.parse().map_err(|_| bad_hunk())?;
            if count > 0 {
                ranges.push(start..=start.checked_add(count - 1).ok_or_else(bad_hunk)?);
            }
        }
    }
    let mut risk = None;
    for (id, ranges) in [(base, old), (candidate, new)] {
        if ranges.is_empty() {
            continue;
        }
        let source = git_text(mirror, ["cat-file", "blob", &format!("{id}:{path}")])?;
        for (name, body) in definitions(&source) {
            if ranges
                .iter()
                .any(|hunk| body.start() <= hunk.end() && hunk.start() <= body.end())
            {
                for (patterns, class) in rules {
                    if patterns.iter().any(|pattern| pattern.is_match(name)) {
                        risk = risk.max(Some(*class));
                    }
                }
            }
        }
    }
    Ok(risk)
}

fn bad_hunk() -> Error {
    Error::new(2, "invalid diff hunk in risk check")
}

// Ignore braces in comments and literals. Scan alternate preprocessor branches
// from the same entry state so equivalent braces are counted only once.
// Only a top-level identifier followed by a balanced parameter list and an
// opening brace is a definition. Lines are one-based, like Git hunk ranges.
fn definitions(source: &str) -> Vec<(&str, RangeInclusive<usize>)> {
    static TOKENS: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r#"(?m)^[\t ]*\#(?:\\\r?\n|[^\n])*|//(?:\\\r?\n|[^\n])*|/\*(?s:.*?)\*/|"(?:\\(?s:.)|[^"\\])*"|'(?:\\(?s:.)|[^'\\])*'|[A-Za-z_][A-Za-z0-9_]*|[^\s]"#)
            .expect("valid C token expression")
    });
    let mut result = Vec::new();
    #[derive(Clone, Copy, Default)]
    struct Context<'a> {
        depth: usize,
        parens: usize,
        previous: &'a str,
        name: &'a str,
        body: Option<(&'a str, usize)>,
    }
    let mut context = Context::default();
    let mut conditionals = Vec::new();
    let (mut offset, mut line) = (0, 1);
    for token in TOKENS.find_iter(source) {
        line += source[offset..token.start()].bytes().filter(|&b| b == b'\n').count();
        offset = token.start();
        let text = token.as_str();
        if let Some(directive) = text.trim_start().strip_prefix('#') {
            match directive.split_ascii_whitespace().next() {
                Some("if" | "ifdef" | "ifndef") => conditionals.push((context, None)),
                Some("else" | "elif") => {
                    if let Some((entry, first_end)) = conditionals.last_mut() {
                        first_end.get_or_insert(context);
                        context = *entry;
                    }
                }
                Some("endif") => {
                    if let Some((_, Some(first_end))) = conditionals.pop() {
                        context = first_end;
                    }
                }
                _ => {}
            }
            continue;
        }
        if text.starts_with("//") || text.starts_with("/*") {
            continue;
        }
        match text {
            "(" if context.depth == 0 => {
                if context.parens == 0 {
                    context.name = context.previous;
                }
                context.parens += 1;
            }
            ")" if context.depth == 0 => context.parens = context.parens.saturating_sub(1),
            "{" => {
                if context.depth == 0 && context.parens == 0 && context.previous == ")" && identifier(context.name) {
                    context.body = Some((context.name, line));
                }
                context.depth += 1;
            }
            "}" => {
                context.depth = context.depth.saturating_sub(1);
                if context.depth == 0
                    && let Some((name, start)) = context.body.take()
                {
                    result.push((name, start..=line));
                }
            }
            _ => {}
        }
        context.previous = text;
    }
    result
}

fn identifier(text: &str) -> bool {
    text.as_bytes()
        .first()
        .is_some_and(|byte| byte.is_ascii_alphabetic() || *byte == b'_')
}

#[cfg(test)]
mod tests;
