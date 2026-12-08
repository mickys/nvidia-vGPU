use crate::Browser;
use rounds_core::managed_browser::{BrowserFile, EVIDENCE_BYTES, EVIDENCE_FILES};
use std::cmp::Reverse;
use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::time::SystemTime;

// Gecko module names are case-sensitive. Flush short-lived child output as it is written.
pub const FIREFOX_LOG_MODULES: &str = "timestamp,sync,ChildProcessLifecycle:3,ipc:4,gfxPlatform:5,Compositor:5,Layers:5,WebRender:5,GLContext:5,WebGL:5,webgl:5";

pub fn firefox_log_path(profile: &Path) -> PathBuf {
    // Leave extension and child suffix construction to Gecko. Its Windows
    // broker uses the mapped child basename to grant access to the log.
    profile.join("firefox-gpu%PID")
}

pub fn edge_profile_args(profile: &str) -> [String; 6] {
    [
        format!("--user-data-dir={profile}"),
        "--no-first-run".into(),
        "--no-default-browser-check".into(),
        "--disable-features=msEdgeWelcomePage".into(),
        "--enable-logging".into(),
        "--v=1".into(),
    ]
}

#[derive(Debug)]
struct Candidate {
    path: PathBuf,
    bytes: u64,
    modified: SystemTime,
    priority: bool,
}

impl Candidate {
    fn new(path: PathBuf, priority: bool) -> Option<Self> {
        let metadata = fs::symlink_metadata(&path).ok()?;
        metadata.is_file().then_some(Self {
            path,
            bytes: metadata.len(),
            modified: metadata.modified().unwrap_or(SystemTime::UNIX_EPOCH),
            priority,
        })
    }
}

fn select(mut candidates: Vec<Candidate>) -> Vec<Candidate> {
    candidates.sort_unstable_by(|a, b| {
        (Reverse(a.priority), Reverse(a.modified), &a.path).cmp(&(Reverse(b.priority), Reverse(b.modified), &b.path))
    });
    let mut remaining = EVIDENCE_BYTES;
    candidates
        .into_iter()
        .filter(|file| {
            if file.bytes > remaining {
                return false;
            }
            remaining -= file.bytes;
            true
        })
        .take(EVIDENCE_FILES)
        .collect()
}

fn directory(path: &Path) -> impl Iterator<Item = fs::DirEntry> {
    fs::read_dir(path).into_iter().flatten().filter_map(Result::ok)
}

pub fn collect(browser: Browser, profile: &Path, evidence: &Path) -> Vec<BrowserFile> {
    let (logs, reports): (Vec<_>, _) = match browser {
        Browser::Edge => (
            vec![profile.join("chrome_debug.log")],
            profile.join("Crashpad").join("reports"),
        ),
        Browser::Firefox => (
            directory(profile)
                .filter(|entry| {
                    let name = entry.file_name();
                    let name = name.to_string_lossy();
                    name.starts_with("firefox-gpu") && name.ends_with(".moz_log")
                })
                .map(|entry| entry.path())
                .collect(),
            profile.join("minidumps"),
        ),
    };
    let files = select(
        logs.into_iter()
            .filter_map(|path| Candidate::new(path, browser == Browser::Edge))
            .filter(|file| browser == Browser::Edge || file.bytes != 0)
            .chain(
                directory(&reports)
                    .map(|entry| entry.path())
                    .filter(|path| {
                        path.extension().is_some_and(|ext| {
                            ext.eq_ignore_ascii_case("dmp") || (browser == Browser::Firefox && ext == "extra")
                        })
                    })
                    .filter_map(|path| Candidate::new(path, browser == Browser::Firefox)),
            )
            .collect(),
    );
    if files.is_empty() || fs::create_dir(evidence).is_err() {
        return Vec::new();
    }
    files
        .into_iter()
        .filter_map(|file| {
            let name = file.path.file_name()?.to_str()?.to_owned();
            if !rounds_core::managed_browser::diagnostic_name(&name) {
                return None;
            }
            let mut data = Vec::new();
            File::open(&file.path)
                .ok()?
                .take(file.bytes + 1)
                .read_to_end(&mut data)
                .ok()?;
            if data.len() as u64 != file.bytes {
                return None;
            }
            let sha256 = rounds_core::sha256(data.as_slice()).ok()?;
            let destination = evidence.join(&name);
            let mut output = crate::portable::Partial::open(destination, |from, to| fs::rename(from, to)).ok()?;
            use crate::Upload;
            output.write_all(&data).ok()?;
            Box::new(output).commit().ok()?;
            Some(BrowserFile {
                name,
                bytes: file.bytes,
                sha256,
            })
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    #[test]
    fn edge_logging_is_runner_owned_and_preserves_a_profile_with_spaces() {
        let args = edge_profile_args(r"C:\Test Space\profile");
        assert_eq!(args[0], r"--user-data-dir=C:\Test Space\profile");
        assert!(args.contains(&"--enable-logging".into()));
        assert!(args.contains(&"--v=1".into()));
    }

    #[test]
    fn copies_profile_files_and_lists_only_committed_copies() {
        let root = std::env::temp_dir().join(format!("rounds-browser-evidence-{}", std::process::id()));
        let profile = root.join("profile");
        let reports = profile.join("Crashpad").join("reports");
        let evidence = root.join("evidence");
        assert!(collect(Browser::Edge, &profile, &evidence).is_empty());
        fs::create_dir_all(&reports).unwrap();
        fs::write(profile.join("chrome_debug.log"), b"log").unwrap();
        fs::write(reports.join("gpu.dmp"), b"dump").unwrap();
        fs::write(reports.join("gpu.meta"), b"ignore").unwrap();
        let files = collect(Browser::Edge, &profile, &evidence);
        let copied: Vec<_> = files
            .iter()
            .map(|file| {
                let bytes = fs::read(evidence.join(&file.name)).unwrap();
                assert_eq!(file.bytes, bytes.len() as u64);
                assert_eq!(file.sha256, rounds_core::sha256(bytes.as_slice()).unwrap());
                (file.name.as_str(), bytes)
            })
            .collect();
        assert_eq!(
            copied,
            [("chrome_debug.log", b"log".to_vec()), ("gpu.dmp", b"dump".to_vec())]
        );
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn firefox_logging_uses_an_extensionless_child_basename() {
        let path = firefox_log_path(Path::new("profile"));
        assert_eq!(path, Path::new("profile").join("firefox-gpu%PID"));
        assert!(FIREFOX_LOG_MODULES.split(',').any(|module| module == "ipc:4"));
        assert!(
            FIREFOX_LOG_MODULES
                .split(',')
                .any(|module| module == "ChildProcessLifecycle:3")
        );
    }

    #[test]
    fn firefox_copies_local_minidump_and_crash_annotations() {
        let root = std::env::temp_dir().join(format!("rounds-firefox-evidence-{}", std::process::id()));
        let profile = root.join("profile");
        let reports = profile.join("minidumps");
        let evidence = root.join("evidence");
        fs::create_dir_all(&reports).unwrap();
        fs::write(reports.join("gpu.dmp"), b"dump").unwrap();
        fs::write(reports.join("gpu.extra"), b"annotations").unwrap();
        fs::write(profile.join("firefox-gpu-child.123.child-3.moz_log"), b"").unwrap();
        fs::write(profile.join("firefox-gpu-child.41.child-1.moz_log"), b"compositor").unwrap();
        let files = collect(Browser::Firefox, &profile, &evidence);
        assert_eq!(files.len(), 3);
        assert!(files.iter().take(2).all(|file| !file.name.ends_with(".moz_log")));
        assert_eq!(files[2].name, "firefox-gpu-child.41.child-1.moz_log");
        assert_eq!(fs::read(evidence.join("gpu.dmp")).unwrap(), b"dump");
        assert_eq!(fs::read(evidence.join("gpu.extra")).unwrap(), b"annotations");
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn selection_prioritizes_log_and_newest_dumps_with_both_caps() {
        fn file(name: &str, bytes: u64, seconds: u64, priority: bool) -> Candidate {
            Candidate {
                path: name.into(),
                bytes,
                modified: SystemTime::UNIX_EPOCH + Duration::from_secs(seconds),
                priority,
            }
        }
        let mut files = vec![
            file("old.dmp", 1, 1, false),
            file("chrome_debug.log", 1, 0, true),
            file("large.dmp", EVIDENCE_BYTES, 99, false),
            file("newest.dmp", EVIDENCE_BYTES - 2, 98, false),
            file("next.dmp", 1, 97, false),
        ];
        files.extend((0..10).map(|i| file(&format!("{i}.dmp"), 1, i + 2, false)));
        assert_eq!(
            select(files).into_iter().map(|file| file.path).collect::<Vec<_>>(),
            ["chrome_debug.log", "newest.dmp", "next.dmp"].map(PathBuf::from)
        );
        let files = (0..10).map(|i| file(&format!("{i}.dmp"), 1, i, false)).collect();
        assert_eq!(
            select(files).into_iter().map(|file| file.path).collect::<Vec<_>>(),
            (2..10)
                .rev()
                .map(|i| PathBuf::from(format!("{i}.dmp")))
                .collect::<Vec<_>>()
        );
    }
}
