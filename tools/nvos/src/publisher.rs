//! Build and deploy the NVOS checklist site from committed sources.
use crate::release::{asset_regex, json, placeholder};
use rounds_core::{exchange::process, sha256, sha256_file, state::State, work};
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::Duration;

const SITE: &str = "windrivers2/nvos";
const LEDGER: &str = "windrivers2/notes/plan5-g01-native-receipt-ledger.md";
const RECEIPT_INDEX: &str = "windrivers2/notes/plan5-matrix-receipts.json";
const SITE_FILES: [&str; 3] = ["Changelog.md", "evidence.html", "index.html"];
const COMMAND_TIMEOUT: u64 = 120;

pub struct Options<'a> {
    pub work: &'a Path,
    pub host: &'a str,
    pub root: &'a str,
    pub url: &'a str,
    pub lock: Option<&'a Path>,
    pub dry_run: bool,
    pub keep_old: bool,
}

fn invalid(message: impl Into<String>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message.into())
}

fn output(command: &mut Command, seconds: u64) -> io::Result<String> {
    let program = command.get_program().to_string_lossy().into_owned();
    let command = std::mem::replace(command, Command::new(&program));
    let result = process::run_bounded(command, vec![program.clone()], Duration::from_secs(seconds), 4 << 20)?;
    if result.exit != Some(0) {
        return Err(io::Error::other(format!(
            "{program} failed ({:?}): {}",
            result.end()?,
            result.stderr.as_deref().unwrap_or_default().trim()
        )));
    }
    Ok(result.stdout.unwrap_or_default())
}

fn validate(options: &Options<'_>) -> io::Result<()> {
    let host = options.host.as_bytes();
    if !host.first().is_some_and(|b| b.is_ascii_alphanumeric() || *b == b'_')
        || !host.iter().all(|b| b.is_ascii_alphanumeric() || b"_.@-".contains(b))
    {
        return Err(invalid("invalid SSH destination"));
    }
    let root = options.root;
    if !root.starts_with('/')
        || root[1..]
            .split('/')
            .any(|part| part.is_empty() || matches!(part, "." | ".."))
        || !root.bytes().all(|b| b.is_ascii_alphanumeric() || b"/_.-".contains(&b))
    {
        return Err(invalid("invalid remote site root"));
    }
    let authority = options
        .url
        .strip_prefix("https://")
        .and_then(|url| url.split('/').next());
    if authority.is_none_or(|host| host.is_empty() || host.contains('@'))
        || options
            .url
            .chars()
            .any(|ch| ch.is_whitespace() || ch.is_control() || matches!(ch, '?' | '#'))
    {
        return Err(invalid("the public site URL must be an HTTPS base URL"));
    }
    Ok(())
}

pub fn publish(state: &State, checkout: &Path, options: &Options<'_>) -> io::Result<Vec<u8>> {
    validate(options)?;
    let checkout = PathBuf::from(
        String::from_utf8(
            work::git(checkout, ["rev-parse", "--show-toplevel"]).map_err(|error| io::Error::other(error.reason))?,
        )
        .map_err(io::Error::other)?
        .trim_end_matches('\n'),
    )
    .canonicalize()?;
    let work_dir = if options.work.is_absolute() {
        options.work.to_path_buf()
    } else {
        std::env::current_dir()?.join(options.work)
    };
    let work_dir = state.path(work_dir)?;
    if work_dir.starts_with(&checkout) {
        return Err(invalid("work must be outside the source checkout"));
    }
    let lock = options
        .lock
        .map(Path::to_path_buf)
        .unwrap_or_else(|| state.tmp().join(".project-flock"));
    let _lock = state.lock_path(&lock, Duration::from_secs(900))?;
    let dirty = work::git(
        &checkout,
        [
            "--no-optional-locks",
            "status",
            "--porcelain=v1",
            "--untracked-files=all",
            "--",
            SITE,
            LEDGER,
            RECEIPT_INDEX,
        ],
    )
    .map_err(|error| io::Error::other(error.reason))?;
    if !dirty.is_empty() {
        return Err(invalid(format!(
            "uncommitted site sources:\n{}",
            String::from_utf8_lossy(&dirty)
        )));
    }
    let head =
        String::from_utf8(work::git(&checkout, ["rev-parse", "HEAD"]).map_err(|error| io::Error::other(error.reason))?)
            .map_err(io::Error::other)?;
    let head = head.trim();

    // A caller can use an existing run directory. Reserve a fresh output directory so
    // a failed attempt cannot inherit old payloads or overwrite publication evidence.
    fs::create_dir_all(&work_dir)?;
    let run = work_dir.join("publish");
    fs::create_dir(&run)?;
    resources(state, &work_dir, &run, "before")?;
    let payload = build(state, &checkout, head, &run)?;
    resources(state, &work_dir, &run, "after-build")?;
    let mut transport = Ssh {
        host: options.host,
        root: options.root,
    };
    let publication = deploy(state, &run, &payload, head, options, &mut transport, |name, digest| {
        fetch(&run, options.url, name, digest)
    })?;
    resources(state, &work_dir, &run, "after-verify")?;
    Ok(publication)
}

fn resources(state: &State, work: &Path, run: &Path, phase: &str) -> io::Result<()> {
    let disk = output(Command::new("df").args(["-B1", "--output=avail", "--"]).arg(work), 30)?;
    let usage = output(Command::new("du").args(["-sb", "--"]).arg(work), 30)?;
    state.write(
        run.join(format!("resources-{phase}.txt")),
        format!("{disk}{usage}").as_bytes(),
    )?;
    let count = |value: Option<&str>| {
        value
            .and_then(|text| text.trim().parse::<u64>().ok())
            .ok_or_else(|| invalid("invalid disk usage output"))
    };
    if count(disk.lines().nth(1))? < (100 << 30) || count(usage.split_whitespace().next())? >= (10 << 30) {
        return Err(io::Error::other("NVOS work directory exceeds disk budget"));
    }
    Ok(())
}

fn build(state: &State, checkout: &Path, head: &str, run: &Path) -> io::Result<PathBuf> {
    let source = run.join("source");
    let archive = run.join("site.tar");
    fs::create_dir(&source)?;
    output(
        Command::new("git")
            .current_dir(checkout)
            .args(["archive", "--format=tar", "-o"])
            .arg(&archive)
            .args([head, "--", SITE, LEDGER, RECEIPT_INDEX]),
        COMMAND_TIMEOUT,
    )?;
    output(
        Command::new("tar").current_dir(&source).arg("-xf").arg(&archive),
        COMMAND_TIMEOUT,
    )?;
    fs::remove_file(archive)?;

    let tool = run.join("tool");
    let dist = run.join("site-dist");
    let scratch = run.join("tmp");
    fs::create_dir(&scratch)?;
    fs::create_dir(&tool)?;
    let env = |command: &mut Command| {
        command
            .current_dir(source.join(SITE))
            .env("TMPDIR", &scratch)
            .env("TMP", &scratch)
            .env("TEMP", &scratch)
            .env("XDG_CACHE_HOME", run.join("cache"))
            .env("XDG_CONFIG_HOME", run.join("config"))
            .env("XDG_DATA_HOME", run.join("data"))
            .env("npm_config_cache", run.parent().unwrap().join("npm-cache"))
            .env("GOMAXPROCS", "2")
            .env("npm_config_logs_dir", run.join("npm-logs"))
            .env("npm_config_update_notifier", "false");
    };
    let mut npm = Command::new("nice");
    npm.args(["npm", "install", "--prefix"]).arg(&tool).args([
        "--no-save",
        "--package-lock=false",
        "--no-audit",
        "--no-fund",
        "vite@7.3.1",
    ]);
    env(&mut npm);
    state.write(run.join("npm-install.log"), output(&mut npm, 300)?.as_bytes())?;
    let mut vite = Command::new("nice");
    vite.arg("node")
        .arg(tool.join("node_modules/vite/bin/vite.js"))
        .args(["build", "--base=./", "--outDir"])
        .arg(&dist)
        .args(["--emptyOutDir", "--config", "vite.config.js"]);
    env(&mut vite);
    state.write(run.join("site-build.log"), output(&mut vite, 300)?.as_bytes())?;
    fs::copy(source.join(SITE).join("Changelog.md"), dist.join("Changelog.md"))?;
    Ok(dist)
}

fn hashed_pattern() -> regex::Regex {
    regex::Regex::new(&format!(r"^(?:{})$", asset_regex().as_str())).unwrap()
}

fn payload_files(dist: &Path) -> io::Result<Vec<String>> {
    let hashed = hashed_pattern();
    let mut assets = BTreeMap::new();
    for entry in fs::read_dir(dist.join("assets"))? {
        let entry = entry?;
        let name = entry.file_name();
        let name = name.to_string_lossy();
        if hashed.is_match(&name) {
            let extension = name.rsplit_once('.').unwrap().1;
            if assets.insert(extension.to_string(), format!("assets/{name}")).is_some() {
                return Err(invalid(format!("multiple NVOS {extension} assets")));
            }
        }
    }
    if assets.len() != 3 {
        return Err(invalid("expected a catalogue, stylesheet and script in the Vite build"));
    }
    let mut files: Vec<_> = assets.into_values().collect();
    files.sort();
    files.extend(SITE_FILES.map(str::to_owned));
    Ok(files)
}

fn check_file(path: &Path, bytes: &[u8]) -> io::Result<()> {
    let pattern = placeholder();
    let text = String::from_utf8_lossy(bytes);
    if let Some(found) = pattern.find(&text) {
        let line = text[..found.start()].bytes().filter(|&b| b == b'\n').count() + 1;
        return Err(invalid(format!(
            "unfilled placeholder: {}:{line}:{}",
            path.display(),
            found.as_str()
        )));
    }
    Ok(())
}

fn read_file(path: &Path) -> io::Result<Vec<u8>> {
    if !fs::symlink_metadata(path)?.is_file() {
        return Err(invalid(format!("expected a regular file: {}", path.display())));
    }
    fs::read(path)
}

pub fn check_directory(path: &Path) -> io::Result<Vec<u8>> {
    fn scan(dir: &Path) -> io::Result<usize> {
        let mut count = 0;
        for entry in fs::read_dir(dir)? {
            let entry = entry?;
            if entry.file_type()?.is_dir() {
                count += scan(&entry.path())?;
            } else {
                check_file(&entry.path(), &read_file(&entry.path())?)?;
                count += 1;
            }
        }
        Ok(count)
    }

    if scan(path)? == 0 {
        return Err(invalid(format!("placeholder check: no files under {}", path.display())));
    }
    Ok(b"placeholder check: none found\n".to_vec())
}

trait Transport {
    fn upload(&mut self, local: &Path, name: &str) -> io::Result<()>;
    fn hashes_and_modes(&mut self, files: &[String]) -> io::Result<(String, String)>;
    fn list(&mut self) -> io::Result<BTreeSet<String>>;
    fn prune(&mut self, files: &[String]) -> io::Result<()>;
}

struct Ssh<'a> {
    host: &'a str,
    root: &'a str,
}

fn ssh_command(program: &str) -> Command {
    let mut command = Command::new(program);
    command.args([
        "-o",
        "BatchMode=yes",
        "-o",
        "StrictHostKeyChecking=yes",
        "-o",
        "UpdateHostKeys=no",
        "-o",
        "ControlMaster=no",
        "-o",
        "ControlPath=none",
        "-o",
        "ConnectTimeout=15",
    ]);
    command
}

impl Ssh<'_> {
    fn remote(&self, script: &str) -> io::Result<String> {
        output(
            ssh_command("ssh")
                .arg(self.host)
                .arg(format!("cd '{}' && {script}", self.root)),
            COMMAND_TIMEOUT,
        )
    }
}

impl Transport for Ssh<'_> {
    fn upload(&mut self, local: &Path, name: &str) -> io::Result<()> {
        // Only fixed page names and validated asset names reach the remote shell.
        let path = Path::new(name);
        let stage = path.with_file_name(format!(".{}.nvos-upload", path.file_name().unwrap().to_string_lossy()));
        let stage = stage.to_string_lossy();
        output(
            ssh_command("scp")
                .arg("--")
                .arg(local)
                .arg(format!("{}:{}/{stage}", self.host, self.root)),
            COMMAND_TIMEOUT,
        )?;
        self.remote(&format!("chmod 644 -- '{stage}' && mv -fT -- '{stage}' '{name}'"))?;
        Ok(())
    }

    fn hashes_and_modes(&mut self, files: &[String]) -> io::Result<(String, String)> {
        let args = files.join(" ");
        Ok((
            self.remote(&format!("sha256sum -- {args}"))?,
            self.remote(&format!("stat -c '%a %n' -- {args}"))?,
        ))
    }

    fn list(&mut self) -> io::Result<BTreeSet<String>> {
        Ok(self
            .remote("find assets -maxdepth 1 -type f -printf '%f\\0'")?
            .split_terminator('\0')
            .map(str::to_owned)
            .collect())
    }

    fn prune(&mut self, files: &[String]) -> io::Result<()> {
        for batch in files.chunks(256) {
            self.remote(&format!("cd assets && rm -f -- {}", batch.join(" ")))?;
        }
        Ok(())
    }
}

struct Download {
    url: String,
    status: u16,
    body: PathBuf,
}

fn fetch(run: &Path, base: &str, name: &str, digest: &str) -> io::Result<Download> {
    let url = format!("{}/{name}?verify={}", base.trim_end_matches('/'), &digest[..16]);
    let body = run.join("http-bodies").join(name.replace('/', "__"));
    let status = output(
        Command::new("curl")
            .args([
                "-q",
                "--fail",
                "--silent",
                "--show-error",
                "--globoff",
                "--proto",
                "=https",
                "--connect-timeout",
                "15",
                "--max-time",
                "30",
                "--max-filesize",
                "67108864",
                "--header",
                "Cache-Control: no-cache",
                "--header",
                "Pragma: no-cache",
                "--user-agent",
                "nvos-publish-verify",
                "--write-out",
                "%{http_code}",
                "--output",
            ])
            .arg(&body)
            .arg("--")
            .arg(&url),
        35,
    )?
    .parse()
    .map_err(|_| invalid("invalid HTTP status"))?;
    Ok(Download { url, status, body })
}

fn prune_list(transport: &mut impl Transport, keep: &BTreeSet<String>) -> io::Result<Vec<String>> {
    let hashed = hashed_pattern();
    Ok(transport
        .list()?
        .into_iter()
        .filter(|name| hashed.is_match(name) && !keep.contains(name))
        .collect())
}

fn verify_table(table: &str, expected: &BTreeMap<String, String>, label: &str) -> io::Result<()> {
    let mut seen = BTreeSet::new();
    for line in table.lines() {
        let (value, name) = line
            .split_once(' ')
            .ok_or_else(|| invalid(format!("malformed {label} table")))?;
        let name = name.trim_start().strip_prefix("./").unwrap_or(name.trim_start());
        if !seen.insert(name) || expected.get(name).map(String::as_str) != Some(value) {
            return Err(invalid(format!("{label} mismatch: {name}")));
        }
    }
    if seen.len() != expected.len() {
        return Err(invalid(format!("incomplete {label} table")));
    }
    Ok(())
}

fn deploy(
    state: &State,
    run: &Path,
    dist: &Path,
    head: &str,
    options: &Options<'_>,
    transport: &mut impl Transport,
    mut fetch: impl FnMut(&str, &str) -> io::Result<Download>,
) -> io::Result<Vec<u8>> {
    let destination = format!("{}:{}", options.host, options.root);
    let files = payload_files(dist)?;
    let mut hashes = BTreeMap::new();
    let mut keep = BTreeSet::new();
    let matcher = asset_regex();
    for name in &files {
        let path = dist.join(name);
        let bytes = read_file(&path)?;
        check_file(&path, &bytes)?;
        if let Some(asset) = name.strip_prefix("assets/") {
            keep.insert(asset.to_string());
        }
        keep.extend(
            matcher
                .find_iter(&String::from_utf8_lossy(&bytes))
                .map(|name| name.as_str().to_string()),
        );
        hashes.insert(name.clone(), sha256(bytes.as_slice())?);
    }
    let table: String = hashes.iter().map(|(name, hash)| format!("{hash}  {name}\n")).collect();
    state.write(run.join("PAYLOAD.sha256"), table.as_bytes())?;
    let plan = |transport: &mut _| -> io::Result<Vec<String>> {
        let files = prune_list(transport, &keep)?;
        let listing: String = files.iter().map(|name| format!("{name}\n")).collect();
        state.write(run.join("prune-list.txt"), listing.as_bytes())?;
        Ok(files)
    };
    if options.dry_run {
        let prune = plan(transport)?;
        return json(&serde_json::json!({
            "dry_run": true, "src_head": head, "destination": destination, "files": hashes,
            "would_remove": if options.keep_old { Vec::new() } else { prune },
        }));
    }
    fs::create_dir(run.join("http-bodies"))?;
    for name in &files {
        transport.upload(&dist.join(name), name)?;
    }
    let (remote, modes) = transport.hashes_and_modes(&files)?;
    state.write(run.join("remote-sha256.txt"), remote.as_bytes())?;
    state.write(run.join("remote-modes.txt"), modes.as_bytes())?;
    verify_table(&remote, &hashes, "remote SHA-256")?;
    let expected_modes = hashes.keys().map(|name| (name.clone(), "644".into())).collect();
    verify_table(&modes, &expected_modes, "remote mode")?;
    let mut results = Vec::new();
    for (name, hash) in &hashes {
        let download = fetch(name, hash)?;
        let actual = sha256_file(&download.body)?;
        if download.status != 200 || &actual != hash {
            return Err(invalid(format!(
                "HTTPS verification failed: {name} (HTTP {})",
                download.status
            )));
        }
        results.push(serde_json::json!({
            "file": name, "url": download.url, "http_status": download.status, "sha256": actual, "matches": true,
        }));
    }
    state.json(run.join("https-verification.json"), &results)?;
    let report = json(&serde_json::json!({
        "src_head": head, "destination": destination, "files": hashes, "remote_sha256_matches": true,
        "remote_modes": expected_modes, "https_hashes_match": true, "verified_file_count": results.len(),
    }))?;
    state.write(run.parent().unwrap().join("PUBLICATION.json"), &report)?;
    if !options.keep_old {
        let removed = plan(transport)?;
        transport
            .prune(&removed)
            .map_err(|error| io::Error::other(format!("published, but pruning failed: {error}")))?;
    }
    Ok(report)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::RefCell;

    struct Directory<'a> {
        path: PathBuf,
        publication: PathBuf,
        events: &'a RefCell<Vec<String>>,
        bad_hash: bool,
    }

    impl Transport for Directory<'_> {
        fn upload(&mut self, local: &Path, name: &str) -> io::Result<()> {
            self.events.borrow_mut().push(format!("upload {name}"));
            fs::copy(local, self.path.join(name))?;
            Ok(())
        }

        fn hashes_and_modes(&mut self, files: &[String]) -> io::Result<(String, String)> {
            let mut hashes = String::new();
            let mut modes = String::new();
            for name in files {
                let digest = if self.bad_hash {
                    "0".repeat(64)
                } else {
                    sha256_file(self.path.join(name))?
                };
                hashes.push_str(&format!("{digest}  {name}\n"));
                modes.push_str(&format!("644 {name}\n"));
            }
            Ok((hashes, modes))
        }

        fn list(&mut self) -> io::Result<BTreeSet<String>> {
            fs::read_dir(self.path.join("assets"))?
                .map(|entry| entry.map(|entry| entry.file_name().into_string().unwrap()))
                .collect()
        }

        fn prune(&mut self, files: &[String]) -> io::Result<()> {
            assert!(self.publication.is_file());
            for name in files {
                self.events.borrow_mut().push(format!("prune {name}"));
                fs::remove_file(self.path.join("assets").join(name))?;
            }
            Ok(())
        }
    }

    #[derive(Debug, PartialEq)]
    enum Case {
        Publish,
        DryRun,
        KeepOld,
        Placeholder,
        RemoteMismatch,
        HttpMismatch,
    }

    fn exercise(case: Case) {
        use std::sync::atomic::{AtomicUsize, Ordering};
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let root = std::env::temp_dir().join(format!(
            "nvos-publisher-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        struct Cleanup(PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        fs::create_dir(&root).unwrap();
        let _cleanup = Cleanup(root.clone());
        let run = root.join("tmp/work/publish");
        let dist = run.join("site-dist");
        let remote = root.join("tmp/remote");
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir_all(dist.join("assets")).unwrap();
        fs::create_dir_all(remote.join("assets")).unwrap();
        let state = State::open(&root).unwrap();
        for (name, body) in [
            ("index.html", "./assets/matrix-ABCDEFGH.js ./assets/matrix-ABCDEFGH.css"),
            ("evidence.html", "evidence"),
            ("Changelog.md", "changelog"),
            ("assets/catalog-ABCDEFGH.json", "{}"),
            ("assets/matrix-ABCDEFGH.css", "style"),
            ("assets/matrix-ABCDEFGH.js", "./catalog-ABCDEFGH.json"),
        ] {
            fs::write(dist.join(name), body).unwrap();
        }
        if case == Case::Placeholder {
            fs::write(dist.join("assets/catalog-ABCDEFGH.json"), "@MISSING_VALUE@").unwrap();
            assert!(check_directory(&dist).is_err());
        } else {
            check_directory(&dist).unwrap();
        }
        fs::write(remote.join("assets/matrix-OLDASSET.js"), "old").unwrap();
        fs::write(remote.join("assets/README.txt"), "keep").unwrap();
        let publication = run.parent().unwrap().join("PUBLICATION.json");
        let events = RefCell::new(Vec::new());
        let mut transport = Directory {
            path: remote.clone(),
            publication: publication.clone(),
            events: &events,
            bad_hash: case == Case::RemoteMismatch,
        };
        let report = deploy(
            &state,
            &run,
            &dist,
            "fixture-head",
            &Options {
                work: &run,
                host: "offline",
                root: "/fixture",
                url: "https://fixture.invalid/",
                lock: None,
                dry_run: case == Case::DryRun,
                keep_old: case == Case::KeepOld,
            },
            &mut transport,
            |name, _| {
                events.borrow_mut().push(format!("fetch {name}"));
                let body = run.join("http-bodies").join(name.replace('/', "__"));
                if case == Case::HttpMismatch {
                    fs::write(&body, "corrupt HTTP reply")?;
                } else {
                    fs::copy(remote.join(name), &body)?;
                }
                Ok(Download {
                    url: format!("file://{}", remote.join(name).display()),
                    status: 200,
                    body,
                })
            },
        );
        let calls = events.into_inner();
        let old_exists = remote.join("assets/matrix-OLDASSET.js").exists();
        assert!(remote.join("assets/README.txt").is_file());
        match case {
            Case::Publish | Case::KeepOld => {
                let result: serde_json::Value = serde_json::from_slice(&report.unwrap()).unwrap();
                assert_eq!(result["verified_file_count"], 6);
                assert!(publication.is_file());
                assert_eq!(old_exists, case == Case::KeepOld);
                assert_eq!(calls.iter().filter(|line| line.starts_with("fetch ")).count(), 6);
                if case == Case::Publish {
                    assert!(calls.last().unwrap().starts_with("prune "));
                    let actions = calls
                        .iter()
                        .filter(|line| !line.starts_with("fetch "))
                        .cloned()
                        .collect::<Vec<_>>();
                    let legacy = include_str!("../../rounds/tests/fixtures/nvos-publisher/legacy-actions.txt");
                    assert_eq!(actions, legacy.lines().collect::<Vec<_>>());
                }
            }
            Case::DryRun => {
                let result: serde_json::Value = serde_json::from_slice(&report.unwrap()).unwrap();
                assert_eq!(result["would_remove"], serde_json::json!(["matrix-OLDASSET.js"]));
                assert!(calls.is_empty());
                assert!(old_exists);
                assert!(!publication.exists());
            }
            Case::Placeholder | Case::RemoteMismatch | Case::HttpMismatch => {
                let expected = match case {
                    Case::Placeholder => "unfilled placeholder",
                    Case::RemoteMismatch => "remote SHA-256 mismatch",
                    Case::HttpMismatch => "HTTPS verification failed",
                    _ => unreachable!(),
                };
                assert!(report.unwrap_err().to_string().contains(expected));
                assert!(old_exists);
                assert!(!publication.exists());
                if case == Case::Placeholder {
                    assert!(calls.is_empty());
                }
                if case == Case::RemoteMismatch {
                    assert!(!calls.iter().any(|line| line.starts_with("fetch ")));
                }
            }
        }
    }

    #[test]
    fn publisher_matches_legacy_upload_and_prune_order() {
        exercise(Case::Publish);
    }

    #[test]
    fn dry_run_and_keep_old() {
        exercise(Case::DryRun);
        exercise(Case::KeepOld);
    }

    #[test]
    fn placeholder_stops_all_transport() {
        exercise(Case::Placeholder);
    }

    #[test]
    fn checksum_failure_preserves_old_assets_and_withholds_receipt() {
        exercise(Case::RemoteMismatch);
        exercise(Case::HttpMismatch);
    }
}
