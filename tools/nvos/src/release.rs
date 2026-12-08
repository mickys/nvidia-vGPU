//! Offline NVOS publishing against a local site copy.
use regex::Regex;
use rounds_core::{
    artifact::{Artifact, BuildProvenance},
    result::job_id_kind,
    sha256, sha256_file,
    state::State,
    versions::Allocation,
    work,
};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::time::Duration;

const INDEX: &str = "index.html";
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

    fn html_entry(&self, version: &str, files: &[FileDigest]) -> String {
        let cards = self
            .cards
            .iter()
            .map(|card| format!("#{card}"))
            .collect::<Vec<_>>()
            .join(", ");
        let mut entry = format!(
            "<li data-commit=\"{}\"><time datetime=\"{}\">{}</time><small>Commit timestamp</small><h3>Release {} — {}</h3><p>Cards {cards}, commit <code>{}</code></p><p>{}</p><p>Artifact SHA-256 sums</p><pre>",
            self.commit,
            escape_html(&self.date),
            escape_html(&self.date),
            version,
            escape_html(&self.title),
            self.commit,
            escape_html(&self.description),
        );
        for file in files {
            entry.push_str(&format!("{}  {}\n", file.sha256, escape_html(&file.path)));
        }
        entry.push_str("</pre></li>\n");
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

pub(crate) fn placeholder() -> Regex {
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

fn escape_html(text: &str) -> String {
    text.replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
        .replace('"', "&quot;")
}

fn file_version(artifact: &Artifact) -> io::Result<&str> {
    let invalid = || refuse("artifact file version, DriverVer, date and build number must agree");
    let versions = &artifact.versions;
    let allocation = Allocation {
        date: versions["date"].as_str().ok_or_else(invalid)?.into(),
        n: versions["n"]
            .as_u64()
            .and_then(|n| u16::try_from(n).ok())
            .ok_or_else(invalid)?,
        seq: 0,
        key: String::new(),
        tree: String::new(),
        profile: String::new(),
        allocated_utc: String::new(),
    };
    let version = versions["file_version"].as_str().ok_or_else(invalid)?;
    if allocation.file_version()? != version
        || versions["driver_ver"].as_str() != Some(allocation.driver_ver()?.as_str())
    {
        return Err(invalid());
    }
    Ok(version)
}

fn verify_build_provenance(
    state: &State,
    artifact: &Artifact,
    revision: &str,
    manifest_sha256: &str,
) -> io::Result<()> {
    let check = |tree: Option<&str>, commit: Option<&str>, stored_hash: Option<&str>| {
        if tree != Some(artifact.tree.as_str()) || commit != Some(revision) {
            return Err(refuse("artifact commit does not match the original build record"));
        }
        if stored_hash != Some(manifest_sha256) {
            return Err(refuse(
                "artifact manifest SHA-256 does not match the original build record",
            ));
        }
        Ok(())
    };
    let path = state.path(format!("artifacts/{}/{}", artifact.key, BuildProvenance::FILE))?;
    match regular(path).and_then(fs::read) {
        Ok(bytes) => {
            let original: BuildProvenance = serde_json::from_slice(&bytes)?;
            if original.schema != BuildProvenance::SCHEMA || original.key != artifact.key {
                return Err(refuse("invalid artifact build provenance"));
            }
            return check(
                Some(&original.tree),
                original.commit.as_deref(),
                Some(&original.manifest_sha256),
            );
        }
        Err(error) if error.kind() == io::ErrorKind::NotFound => {}
        Err(error) => return Err(error),
    }

    // Artifacts published before the sidecar was introduced can use their
    // retained original result. Cache hits cannot establish provenance.
    let runs = match fs::read_dir(state.path("runs")?) {
        Ok(runs) => runs,
        Err(error) if error.kind() == io::ErrorKind::NotFound => {
            return Err(refuse("original build record is required to verify the artifact"));
        }
        Err(error) => return Err(error),
    };
    let mut matched = false;
    for run in runs {
        let run = run?;
        let name = run.file_name();
        let Some(id) = name.to_str().filter(|id| job_id_kind(id) == Some("build")) else {
            continue;
        };
        let path = state.path(run.path().join("result.json"))?;
        let bytes = match regular(path).and_then(fs::read) {
            Ok(bytes) => bytes,
            Err(error) if error.kind() == io::ErrorKind::NotFound => continue,
            Err(error) => return Err(error),
        };
        let result: serde_json::Value = serde_json::from_slice(&bytes)?;
        let stored = &result["build"]["artifact"];
        if result["schema"] != "rounds.result/1"
            || result["kind"] != "build"
            || result["job_id"] != id
            || stored["key"] != artifact.key
            || stored["reused"].as_bool() != Some(false)
        {
            continue;
        }
        check(
            result["inputs"]["tree"].as_str(),
            result["inputs"]["commit"].as_str(),
            stored["manifest_sha256"].as_str(),
        )?;
        matched = true;
    }
    if !matched {
        return Err(refuse("original build record is required to verify the artifact"));
    }
    Ok(())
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
        let version = file_version(&artifact)?.to_owned();
        let manifest_sha256 = digest(&bytes)?;
        verify_build_provenance(state, &artifact, revision, &manifest_sha256)?;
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
            manifest_sha256,
            version,
            files: files.into_values().collect(),
        })
    }

    fn entry(&self) -> String {
        self.change.entry(Some(&self.version), &self.files)
    }

    fn update_index(&self, old: &str) -> io::Result<String> {
        let section = Regex::new(r#"<article\b[^>]*\bid="changelog"[^>]*>"#).unwrap();
        let list = Regex::new(r"<ol\b[^>]*>").unwrap();
        let start = section
            .find(old)
            .ok_or_else(|| refuse("missing page changelog section"))?
            .end();
        let (body, _) = old[start..]
            .split_once("</article>")
            .ok_or_else(|| refuse("unclosed page changelog section"))?;
        let insert = start
            + list
                .find(body)
                .ok_or_else(|| refuse("missing page changelog list"))?
                .end();
        let entry = self.change.html_entry(&self.version, &self.files);
        if body.contains(&entry) {
            return Err(refuse("page changelog already contains this entry"));
        }
        Ok(format!("{}\n{entry}{}", &old[..insert], &old[insert..]))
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
    index_html: String,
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

    fn snapshot(&self, replacement: Option<(&str, &str)>) -> io::Result<BTreeMap<String, String>> {
        let matcher = asset_regex();
        let mut inputs = vec![CHANGELOG.to_owned(), INDEX.into(), "evidence.html".into()];
        let mut hashes = BTreeMap::new();
        while let Some(path) = inputs.pop() {
            if hashes.contains_key(&path) {
                continue;
            }
            let bytes = match (path.as_str(), replacement) {
                (CHANGELOG, Some((text, _))) | (INDEX, Some((_, text))) => text.as_bytes().to_vec(),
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
        let old_index = self.read(INDEX)?;
        if digest(&old)? != before[CHANGELOG] || digest(&old_index)? != before[INDEX] {
            return Err(refuse("site changelog changed during preparation"));
        }
        let old = String::from_utf8(old).map_err(io::Error::other)?;
        let changelog = prepend(&entry, &old)?;
        let index = release.update_index(&String::from_utf8(old_index).map_err(io::Error::other)?)?;
        let after = self.snapshot(Some((&changelog, &index)))?;
        if !same_unchanged_files(&before, &after) {
            return Err(refuse("site files or asset references changed during preparation"));
        }
        let document = Preview {
            schema: PREVIEW_SCHEMA.into(),
            release,
            entry,
            before,
            after,
            changelog,
            index_html: index,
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
            || preview.after.get(INDEX) != Some(&digest(preview.index_html.as_bytes())?)
            || !same_unchanged_files(&preview.before, &preview.after)
        {
            return Err(refuse("preview no longer matches release inputs"));
        }

        let _lock = self.state.lock("nvos-publish", Duration::from_secs(5))?;
        let current = self.snapshot(None)?;
        if current == preview.after {
            return Ok(());
        }
        let mut intermediate = preview.before.clone();
        let changelog_hash = digest(preview.changelog.as_bytes())?;
        intermediate.insert(CHANGELOG.into(), changelog_hash.clone());
        if current != preview.before && current != intermediate {
            return Err(refuse("site changed since preview; prepare a new preview"));
        }

        // Reconstruct the approved change even when a previous publish stopped after
        // replacing the Markdown. The HTML is always the last file written.
        let old = preview
            .changelog
            .strip_prefix(&preview.entry)
            .ok_or_else(|| refuse("preview changelog does not contain its entry"))?;
        if preview.before.get(CHANGELOG) != Some(&digest(old.as_bytes())?)
            || prepend(&preview.entry, old)? != preview.changelog
        {
            return Err(refuse("preview changelog does not match the entry and previous site"));
        }
        let old_index = self.read(INDEX)?;
        if preview.before.get(INDEX) != Some(&digest(&old_index)?) {
            return Err(refuse("page changed since preview; prepare a new preview"));
        }
        let index = verified.update_index(&String::from_utf8(old_index).map_err(io::Error::other)?)?;
        if index != preview.index_html || self.snapshot(Some((&preview.changelog, &index)))? != preview.after {
            return Err(refuse("regenerated site does not match preview"));
        }
        if current.get(CHANGELOG) != Some(&changelog_hash) {
            self.state
                .write(format!("{SITE}/{CHANGELOG}"), preview.changelog.as_bytes())?;
        }
        self.state.write(format!("{SITE}/{INDEX}"), index.as_bytes())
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

fn same_unchanged_files(before: &BTreeMap<String, String>, after: &BTreeMap<String, String>) -> bool {
    before
        .iter()
        .filter(|(path, _)| !matches!(path.as_str(), CHANGELOG | INDEX))
        .eq(after
            .iter()
            .filter(|(path, _)| !matches!(path.as_str(), CHANGELOG | INDEX)))
}

pub(crate) fn asset_regex() -> Regex {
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
