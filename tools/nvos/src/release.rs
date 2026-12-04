//! Offline NVOS publishing against a local site copy.
use regex::Regex;
use rounds_core::{artifact::Artifact, sha256, sha256_file, state::State, work};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::time::Duration;

const CHANGELOG: &str = "Changelog.md";
const SITE: &str = "nvos-site";
const PREVIEW_SCHEMA: &str = "nvos.preview/1";
const APPROVAL_SCHEMA: &str = "nvos.approval/1";

fn refuse(message: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

pub fn json(value: &impl Serialize) -> io::Result<Vec<u8>> {
    let mut bytes = serde_json::to_vec_pretty(value)?;
    bytes.push(b'\n');
    Ok(bytes)
}

fn digest(bytes: &[u8]) -> io::Result<String> {
    sha256(bytes)
}

fn is_hex(value: &str, len: usize) -> bool {
    value.len() == len && value.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
}

fn record(kind: &str, id: &str) -> io::Result<PathBuf> {
    if !is_hex(id, 64) {
        return Err(refuse("expected a SHA-256 identifier"));
    }
    Ok(format!("state/nvos/{kind}/{id}.json").into())
}

fn regular(path: PathBuf) -> io::Result<PathBuf> {
    if !fs::symlink_metadata(&path)?.is_file() {
        return Err(refuse("expected a regular file"));
    }
    Ok(path)
}

#[derive(Serialize, Deserialize, PartialEq, Eq)]
struct Change {
    title: String,
    commit: String,
    date: String,
    cards: BTreeSet<u32>,
    description: String,
}

impl Change {
    fn from_git(repo: &Path, revision: &str, cards: BTreeSet<u32>, description: String) -> io::Result<(Self, String)> {
        if cards.is_empty() || cards.contains(&0) {
            return Err(refuse("at least one positive card number is required"));
        }
        let output = work::git(
            repo,
            [
                "--no-replace-objects",
                "--no-lazy-fetch",
                "-c",
                "log.showSignature=false",
                "show",
                "-s",
                "--format=%H%x00%T%x00%cI%x00%s",
                revision,
                "--",
            ],
        )
        .map_err(|error| refuse(&error.reason))?;
        let text = std::str::from_utf8(&output).map_err(io::Error::other)?;
        let mut fields = text.trim_end_matches('\n').splitn(4, '\0');
        let commit = fields
            .next()
            .filter(|s| is_hex(s, 40))
            .ok_or_else(|| refuse("invalid Git commit"))?;
        let tree = fields
            .next()
            .filter(|s| is_hex(s, 40))
            .ok_or_else(|| refuse("invalid Git tree"))?;
        let date = fields
            .next()
            .filter(|s| !s.is_empty())
            .ok_or_else(|| refuse("missing Git date"))?;
        let title = fields
            .next()
            .filter(|s| !s.is_empty() && !s.chars().any(char::is_control))
            .ok_or_else(|| refuse("missing or invalid Git subject"))?;
        Ok((
            Self {
                title: title.into(),
                commit: commit.into(),
                date: date.into(),
                cards,
                description,
            },
            tree.into(),
        ))
    }

    fn entry(&self, version: Option<&str>, files: &[FileDigest]) -> String {
        let title: String = self
            .title
            .chars()
            .flat_map(|ch| {
                let escape = ch.is_ascii_punctuation();
                escape.then_some('\\').into_iter().chain([ch])
            })
            .collect();
        let cards = self
            .cards
            .iter()
            .map(|card| format!("#{card}"))
            .collect::<Vec<_>>()
            .join(", ");
        let prefix = version.map_or_else(String::new, |v| format!("Release {v} — "));
        let mut entry = format!(
            "## {prefix}{title} (cards {cards}, commit `{}`, {})\n\n{}\n\n",
            self.commit,
            self.date,
            escape_description(&self.description)
        );
        if !files.is_empty() {
            entry.push_str("Artifact SHA-256 sums\n\n```text\n");
            for file in files {
                entry.push_str(&format!("{}  {}\n", file.sha256, file.path));
            }
            entry.push_str("```\n\n");
        }
        entry
    }
}

fn description(path: &Path) -> io::Result<String> {
    let text = fs::read_to_string(path)?;
    Ok(validate_description(&text)?.to_owned())
}

fn validate_description(text: &str) -> io::Result<&str> {
    let paragraph = text
        .strip_suffix("\r\n")
        .or_else(|| text.strip_suffix('\n'))
        .unwrap_or(text);
    if paragraph.is_empty()
        || paragraph.trim() != paragraph
        || paragraph.chars().count() > 2000
        || paragraph.chars().any(char::is_control)
        || paragraph.starts_with(['#', '>', '-', '+', '*', '`', '~'])
        || paragraph.contains(['<', '>'])
        || placeholder().is_match(paragraph)
        || Regex::new(r"^[0-9]+[.)] ").unwrap().is_match(paragraph)
    {
        return Err(refuse(
            "description must be one plain-text paragraph of 1–2,000 characters",
        ));
    }
    Ok(paragraph)
}

fn placeholder() -> Regex {
    Regex::new(r"@[A-Z_]+@").unwrap()
}

fn escape_description(text: &str) -> String {
    text.chars()
        .flat_map(|ch| {
            let escape = matches!(ch, '\\' | '`' | '*' | '_' | '[' | ']' | '&' | '~' | '!');
            escape.then_some('\\').into_iter().chain([ch])
        })
        .collect()
}

#[derive(Serialize, Deserialize, PartialEq, Eq)]
struct FileDigest {
    path: String,
    bytes: u64,
    sha256: String,
}

#[derive(Serialize, Deserialize, PartialEq, Eq)]
struct Release {
    change: Change,
    artifact: String,
    manifest_sha256: String,
    version: String,
    files: Vec<FileDigest>,
}

impl Release {
    fn derive(state: &State, repo: &Path, key: &str, cards: BTreeSet<u32>, description: String) -> io::Result<Self> {
        if !is_hex(key, 64) {
            return Err(refuse("invalid artifact key"));
        }
        let base = format!("artifacts/{key}");
        let bytes = fs::read(regular(state.path(format!("{base}/manifest.json"))?)?)?;
        let artifact: Artifact = serde_json::from_slice(&bytes)?;
        if artifact.schema != "rounds.artifact/1" || artifact.key != key || digest(artifact.key_text.as_bytes())? != key
        {
            return Err(refuse("artifact manifest does not match the requested key"));
        }
        let revision = artifact
            .commit
            .as_deref()
            .filter(|s| is_hex(s, 40))
            .ok_or_else(|| refuse("artifact requires a full source commit"))?;
        let (change, tree) = Change::from_git(repo, revision, cards, description)?;
        if change.commit != revision
            || artifact.tree != tree
            || artifact.key_text.lines().nth(1) != Some(&format!("tree {tree}"))
        {
            return Err(refuse("artifact commit does not match its keyed Git tree"));
        }
        let version = artifact.versions["file_version"]
            .as_str()
            .filter(|s| {
                s.split('.').count() == 4
                    && s.split('.')
                        .all(|part| part.bytes().all(|b| b.is_ascii_digit()) && part.parse::<u16>().is_ok())
            })
            .ok_or_else(|| refuse("invalid artifact file version"))?;
        let mut files = BTreeMap::new();
        for file in artifact.files {
            if file.path.split('/').any(|part| {
                part.is_empty()
                    || matches!(part, "." | "..")
                    || !part
                        .bytes()
                        .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'-' | b'.' | b' '))
            }) {
                return Err(refuse("invalid artifact file path"));
            }
            let path = regular(state.path(format!("{base}/{}", file.path))?)?;
            let actual = FileDigest {
                path: file.path.clone(),
                bytes: fs::metadata(&path)?.len(),
                sha256: sha256_file(&path)?,
            };
            if actual.bytes != file.bytes || actual.sha256 != file.sha256 || files.insert(file.path, actual).is_some() {
                return Err(refuse("artifact file size, digest or path does not match its manifest"));
            }
        }
        if files.is_empty() {
            return Err(refuse("artifact manifest has no files"));
        }
        Ok(Self {
            change,
            artifact: key.into(),
            manifest_sha256: digest(&bytes)?,
            version: version.into(),
            files: files.into_values().collect(),
        })
    }

    fn entry(&self) -> String {
        self.change.entry(Some(&self.version), &self.files)
    }
}

#[derive(Serialize, Deserialize)]
struct Preview {
    schema: String,
    release: Release,
    entry: String,
    before: BTreeMap<String, String>,
    after: BTreeMap<String, String>,
    changelog: String,
}

#[derive(Deserialize)]
#[serde(rename_all = "lowercase")]
enum Approver {
    Owner,
    Coordinator,
}

#[derive(Deserialize)]
struct Approval {
    schema: String,
    preview_id: String,
    #[serde(rename = "approver")]
    _approver: Approver,
}

pub struct Site<'a> {
    state: &'a State,
    repo: &'a Path,
}

impl<'a> Site<'a> {
    pub fn new(state: &'a State, repo: &'a Path) -> Self {
        Self { state, repo }
    }

    fn read(&self, path: &str) -> io::Result<Vec<u8>> {
        fs::read(regular(self.state.path(format!("{SITE}/{path}"))?)?)
    }

    fn snapshot(&self, changelog: Option<&str>) -> io::Result<BTreeMap<String, String>> {
        let matcher = asset_regex();
        let mut inputs = vec![CHANGELOG.to_owned(), "index.html".into(), "evidence.html".into()];
        let mut hashes = BTreeMap::new();
        while let Some(path) = inputs.pop() {
            if hashes.contains_key(&path) {
                continue;
            }
            let bytes = match (path.as_str(), changelog) {
                (CHANGELOG, Some(text)) => text.as_bytes().to_vec(),
                _ => self.read(&path)?,
            };
            let text = String::from_utf8_lossy(&bytes);
            if placeholder().is_match(&text) {
                return Err(refuse("site contains an unresolved placeholder"));
            }
            inputs.extend(matcher.find_iter(&text).map(|name| format!("assets/{}", name.as_str())));
            hashes.insert(path, digest(&bytes)?);
        }
        Ok(hashes)
    }

    pub fn prepare(&self, key: &str, cards: BTreeSet<u32>, desc: &Path) -> io::Result<String> {
        let release = Release::derive(self.state, self.repo, key, cards, description(desc)?)?;
        let entry = release.entry();
        let before = self.snapshot(None)?;
        let old = self.read(CHANGELOG)?;
        if digest(&old)? != before[CHANGELOG] {
            return Err(refuse("site changelog changed during preparation"));
        }
        let old = String::from_utf8(old).map_err(io::Error::other)?;
        let changelog = prepend(&entry, &old)?;
        let after = self.snapshot(Some(&changelog))?;
        if !same_assets_and_pages(&before, &after) {
            return Err(refuse("site files or asset references changed during preparation"));
        }
        let document = Preview {
            schema: PREVIEW_SCHEMA.into(),
            release,
            entry,
            before,
            after,
            changelog,
        };
        let bytes = json(&document)?;
        let id = digest(&bytes)?;
        self.state.write(record("previews", &id)?, &bytes)?;
        Ok(id)
    }

    pub fn preview(&self, id: &str) -> io::Result<Vec<u8>> {
        let bytes = fs::read(regular(self.state.path(record("previews", id)?)?)?)?;
        if digest(&bytes)? != id || serde_json::from_slice::<Preview>(&bytes)?.schema != PREVIEW_SCHEMA {
            return Err(refuse("preview record does not match its digest or schema"));
        }
        Ok(bytes)
    }

    pub fn publish(&self, id: &str, approval_id: &str) -> io::Result<()> {
        let bytes = self.preview(id)?;
        let approval_path = self.state.path(record("approvals", approval_id)?)?;
        let approval_bytes = regular(approval_path).and_then(fs::read).map_err(|error| {
            if error.kind() == io::ErrorKind::NotFound {
                refuse("owner or coordinator approval is required")
            } else {
                error
            }
        })?;
        let approval: Approval = serde_json::from_slice(&approval_bytes)?;
        if digest(&approval_bytes)? != approval_id || approval.schema != APPROVAL_SCHEMA || approval.preview_id != id {
            return Err(refuse("approval does not match the preview digest"));
        }
        let preview: Preview = serde_json::from_slice(&bytes)?;
        let metadata = &preview.release;
        let description = validate_description(&metadata.change.description)?.to_owned();
        let verified = Release::derive(
            self.state,
            self.repo,
            &metadata.artifact,
            metadata.change.cards.clone(),
            description,
        )?;
        if verified != preview.release
            || preview.entry != verified.entry()
            || !same_assets_and_pages(&preview.before, &preview.after)
        {
            return Err(refuse("preview no longer matches release inputs"));
        }

        let _lock = self.state.lock("nvos-publish", Duration::from_secs(5))?;
        let current = self.snapshot(None)?;
        if current == preview.after {
            return Ok(());
        }
        if current != preview.before || self.snapshot(Some(&preview.changelog))? != preview.after {
            return Err(refuse("site changed since preview; prepare a new preview"));
        }
        let old = String::from_utf8(self.read(CHANGELOG)?).map_err(io::Error::other)?;
        if prepend(&preview.entry, &old)? != preview.changelog {
            return Err(refuse("preview changelog does not match the entry and current site"));
        }
        self.state
            .write(format!("{SITE}/{CHANGELOG}"), preview.changelog.as_bytes())
    }

    pub fn assets(&self, dry_run: bool) -> io::Result<Vec<u8>> {
        let listing = fs::read_to_string(regular(self.state.path("nvos-assets.txt")?)?)?;
        let assets: BTreeSet<_> = listing.lines().collect();
        let snapshot = self.snapshot(None)?;
        let hashed = Regex::new(&format!(r"^(?:{})$", asset_regex().as_str())).unwrap();
        let unreferenced: Vec<_> = assets
            .iter()
            .filter(|name| hashed.is_match(name) && !snapshot.contains_key(&format!("assets/{name}")))
            .collect();
        json(&serde_json::json!({
            "schema": "nvos.assets/1", "dry_run": dry_run, "assets": assets,
            "unreferenced": unreferenced, "exit_code": 0
        }))
    }
}

fn same_assets_and_pages(before: &BTreeMap<String, String>, after: &BTreeMap<String, String>) -> bool {
    before
        .iter()
        .filter(|(path, _)| path.as_str() != CHANGELOG)
        .eq(after.iter().filter(|(path, _)| path.as_str() != CHANGELOG))
}

fn asset_regex() -> Regex {
    Regex::new(r"catalog-[A-Za-z0-9_-]{8}\.json|matrix-[A-Za-z0-9_-]{8}\.(?:js|css)").unwrap()
}

fn prepend(entry: &str, old: &str) -> io::Result<String> {
    if old.contains(entry) {
        return Err(refuse("changelog already contains this entry"));
    }
    Ok(format!("{entry}{old}"))
}

pub fn add_changelog(state: &State, repo: &Path, cards: BTreeSet<u32>, desc: &Path) -> io::Result<()> {
    let repo = repo.canonicalize()?;
    if repo.parent() != Some(state.path("work")?.as_path()) || !state.path(repo.join(".git"))?.is_dir() {
        return Err(refuse("changelog add requires a private work clone under tmp/work"));
    }
    let path = state.path(repo.join("windrivers2/nvos").join(CHANGELOG))?;
    let (change, _) = Change::from_git(&repo, "HEAD^{commit}", cards, description(desc)?)?;
    let _lock = state.lock("nvos-changelog", Duration::from_secs(5))?;
    let old = fs::read_to_string(regular(path.clone())?)?;
    let entry = change.entry(None, &[]);
    state.write(path, prepend(&entry, &old)?.as_bytes())
}
