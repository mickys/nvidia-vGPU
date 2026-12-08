use nvos::publisher::{self, Options};
use nvos::release::{Site, add_changelog, json};
use rounds_core::{state::State, work::parse_card};
use std::collections::BTreeSet;
use std::ffi::OsString;
use std::io::{self, Write};
use std::path::{Path, PathBuf};

enum Command<'a> {
    SitePublish(Options<'a>),
    SiteCheck(&'a Path),
    Prepare {
        artifact: &'a str,
        cards: BTreeSet<u32>,
        description: &'a Path,
    },
    Preview(&'a str),
    Publish {
        preview: &'a str,
        approval: &'a str,
    },
    Changelog {
        cards: BTreeSet<u32>,
        description: &'a Path,
    },
    Assets {
        dry_run: bool,
    },
}

fn change_args(args: &[OsString], release: bool) -> Option<Command<'_>> {
    let mut artifact = None;
    let mut cards = BTreeSet::new();
    let mut description = None;
    let (pairs, remainder) = args.as_chunks::<2>();
    for pair in pairs {
        match pair[0].to_str()? {
            "--artifact" if release && artifact.is_none() => artifact = Some(pair[1].to_str()?),
            "--card" if cards.insert(parse_card(pair[1].to_str()?)?) => {}
            "--description" if description.is_none() => description = Some(Path::new(&pair[1])),
            _ => return None,
        }
    }
    let description = description?;
    if !remainder.is_empty() || cards.is_empty() {
        return None;
    }
    if release {
        Some(Command::Prepare {
            artifact: artifact?,
            cards,
            description,
        })
    } else if cards.len() == 1 {
        Some(Command::Changelog { cards, description })
    } else {
        None
    }
}

fn site_options(mut args: &[OsString]) -> Option<Options<'_>> {
    let mut work = None;
    let mut host = "s.www";
    let mut root = "/var/www/html/nvos";
    let mut url = "https://nowlive.ro/nvos/";
    let mut lock = None;
    let mut dry_run = false;
    let mut keep_old = false;
    while let [flag, rest @ ..] = args {
        match (flag.to_str()?, rest) {
            ("--dry-run", _) => dry_run = true,
            ("--keep-old", _) => keep_old = true,
            (name, [value, tail @ ..]) => {
                match name {
                    "--work" => work = Some(Path::new(value)),
                    "--host" => host = value.to_str()?,
                    "--root" => root = value.to_str()?,
                    "--url" => url = value.to_str()?,
                    "--lock" => lock = Some(Path::new(value)),
                    _ => return None,
                }
                args = tail;
                continue;
            }
            _ => return None,
        }
        args = rest;
    }
    Some(Options {
        work: work?,
        host,
        root,
        url,
        lock,
        dry_run,
        keep_old,
    })
}

fn parse(args: &[OsString]) -> Option<Command<'_>> {
    let [group, verb, rest @ ..] = args else { return None };
    match (group.to_str()?, verb.to_str()?, rest) {
        ("site", "publish", args) => Some(Command::SitePublish(site_options(args)?)),
        ("site", "check", [dir]) => Some(Command::SiteCheck(Path::new(dir))),
        ("release", "prepare", args) => change_args(args, true),
        ("release", "preview", [preview]) => Some(Command::Preview(preview.to_str()?)),
        ("release", "publish", [preview, flag, approval]) if flag == "--approval" => Some(Command::Publish {
            preview: preview.to_str()?,
            approval: approval.to_str()?,
        }),
        ("changelog", "add", args) => change_args(args, false),
        ("assets", "list", []) => Some(Command::Assets { dry_run: false }),
        ("assets", "prune", [flag]) if flag == "--dry-run" => Some(Command::Assets { dry_run: true }),
        _ => None,
    }
}

fn root() -> io::Result<PathBuf> {
    std::env::current_dir()?
        .ancestors()
        .find(|dir| dir.join("src/.git").exists() && dir.join("tmp").is_dir())
        .map(Path::to_path_buf)
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "workspace requires --root"))
}

pub fn run(mut args: &[OsString]) -> Option<u8> {
    let mut selected = None;
    let mut json_errors = false;
    loop {
        match args {
            [flag, path, rest @ ..] if flag == "--root" && selected.is_none() => {
                selected = Some(PathBuf::from(path));
                args = rest;
            }
            [flag, rest @ ..] if flag == "--json" && !json_errors => {
                json_errors = true;
                args = rest;
            }
            _ => break,
        }
    }
    let command = parse(args)?;
    let result = match command {
        Command::SiteCheck(dir) => publisher::check_directory(dir),
        command => execute(selected.map_or_else(root, Ok), command),
    }
    .and_then(|bytes| io::stdout().write_all(&bytes));
    Some(match result {
        Ok(()) => 0,
        Err(error) => {
            let code = match error.kind() {
                io::ErrorKind::InvalidData | io::ErrorKind::InvalidInput | io::ErrorKind::NotFound => 2,
                _ => 4,
            };
            if json_errors {
                println!(
                    "{}",
                    serde_json::json!({"schema":"rounds.error/1", "message":error.to_string(), "exit_code":code})
                );
            } else {
                eprintln!("nvos: {error}");
            }
            code
        }
    })
}

fn execute(root: io::Result<PathBuf>, command: Command<'_>) -> io::Result<Vec<u8>> {
    let root = root?;
    let state = State::open(&root)?;
    let repo = root.join("src");
    let site = Site::new(&state, &repo);
    match command {
        Command::SitePublish(options) => publisher::publish(&state, &std::env::current_dir()?, &options),
        Command::SiteCheck(dir) => publisher::check_directory(dir),
        Command::Prepare {
            artifact,
            cards,
            description,
        } => {
            let preview_id = site.prepare(artifact, cards, description)?;
            json(&serde_json::json!({"schema":"nvos.preview-ref/1", "preview_id":preview_id, "exit_code":0}))
        }
        Command::Preview(id) => site.preview(id),
        Command::Publish { preview, approval } => {
            site.publish(preview, approval)?;
            json(&serde_json::json!({"schema":"nvos.publish/1", "preview_id":preview, "exit_code":0}))
        }
        Command::Changelog { cards, description } => {
            add_changelog(&state, &std::env::current_dir()?, cards, description)?;
            json(&serde_json::json!({"schema":"nvos.changelog/1", "exit_code":0}))
        }
        Command::Assets { dry_run } => site.assets(dry_run),
    }
}
