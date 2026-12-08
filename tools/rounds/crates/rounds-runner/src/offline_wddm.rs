//! WinPE offline WDDM servicing. A failed operation leaves its evidence on
//! the disposable image and cannot be retried on that image.

use std::{
    fs::{self, File},
    io::{self, Read, Write},
    path::Path,
};

pub(crate) const INF: &str = "osvgpu-wddm.inf";
const INVENTORY_LIMIT: u64 = 8 * 1024 * 1024;

pub(crate) fn drive(value: &str) -> io::Result<u8> {
    match value.as_bytes() {
        [letter, b':'] if letter.is_ascii_alphabetic() => Ok(letter.to_ascii_uppercase()),
        _ => Err(invalid("expected a drive letter followed by ':'")),
    }
}

fn published_name(value: &str) -> io::Result<String> {
    let name = value.to_ascii_lowercase();
    let number = name.strip_prefix("oem").and_then(|name| name.strip_suffix(".inf"));
    if number.is_some_and(|number| !number.is_empty() && number.bytes().all(|b| b.is_ascii_digit())) {
        Ok(name)
    } else {
        Err(invalid("expected a published INF name such as oem4.inf"))
    }
}

fn version(value: &str) -> io::Result<&str> {
    let valid_component =
        |component: &str| component.parse::<u16>().is_ok() && component.bytes().all(|b| b.is_ascii_digit());
    if value.split('.').count() == 4 && value.split('.').all(valid_component) {
        Ok(value)
    } else {
        Err(invalid("expected a four-component driver version"))
    }
}

fn invalid(message: impl Into<String>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidInput, message.into())
}

pub(crate) enum Action<'a> {
    Stage {
        old: String,
    },
    Select {
        old: String,
        old_version: &'a str,
        new: String,
        new_version: &'a str,
    },
}

impl<'a> Action<'a> {
    pub(crate) fn parse(args: &'a [&str]) -> io::Result<Self> {
        match *args {
            [old] => Ok(Self::Stage {
                old: published_name(old)?,
            }),
            [old, old_version, new, new_version] => {
                let (old, new) = (published_name(old)?, published_name(new)?);
                if old == new || old_version == new_version {
                    return Err(invalid("the baseline and candidate must have different identities"));
                }
                Ok(Self::Select {
                    old,
                    old_version: version(old_version)?,
                    new,
                    new_version: version(new_version)?,
                })
            }
            _ => Err(invalid("expected OLD_INF or OLD_INF OLD_VERSION NEW_INF NEW_VERSION")),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Dism<'a> {
    Inventory,
    Add(&'a Path),
    Remove(&'a str),
}

fn bounded_read(path: &Path) -> io::Result<Vec<u8>> {
    let mut bytes = Vec::new();
    File::open(path)?.take(INVENTORY_LIMIT + 1).read_to_end(&mut bytes)?;
    if bytes.len() as u64 > INVENTORY_LIMIT {
        return Err(invalid(format!("oversize evidence file {}", path.display())));
    }
    Ok(bytes)
}

fn inventory(path: &Path) -> io::Result<String> {
    let bytes = bounded_read(path)?;
    if let Some(utf16) = bytes.strip_prefix(&[0xff, 0xfe]) {
        let (units, tail) = utf16.as_chunks::<2>();
        if !tail.is_empty() {
            return Err(invalid("truncated UTF-16 DISM inventory"));
        }
        let units: Vec<_> = units.iter().copied().map(u16::from_le_bytes).collect();
        return String::from_utf16(&units).map_err(|_| invalid("invalid UTF-16 DISM inventory"));
    }
    // English identifiers are ASCII. Provider names can use the console code page.
    Ok(String::from_utf8_lossy(&bytes)
        .trim_start_matches('\u{feff}')
        .to_owned())
}

fn check_entry(table: &str, name: &str, expected: Option<&str>, present: bool) -> io::Result<()> {
    let mut seen = false;
    for row in table.lines() {
        let mut cells = row.split('|').map(str::trim);
        let published = cells.next().unwrap_or_default();
        if !published
            .split_ascii_whitespace()
            .next()
            .is_some_and(|word| word.eq_ignore_ascii_case(name))
        {
            continue;
        }
        let fields: Vec<_> = cells.collect();
        if !present
            || seen
            || !published.eq_ignore_ascii_case(name)
            || fields.len() != 6
            || fields.iter().any(|cell| cell.is_empty())
            || !fields[0].eq_ignore_ascii_case(INF)
            || expected.is_some_and(|expected| expected != fields[5])
        {
            return Err(invalid(format!("unexpected DISM entry for {name}")));
        }
        seen = true;
    }
    if seen != present {
        return Err(invalid(format!("missing DISM entry for {name}")));
    }
    Ok(())
}

fn record(report: &Path, name: &str, data: &str) -> io::Result<()> {
    let temp = report.join(format!("{name}.partial"));
    let mut file = File::create_new(&temp)?;
    file.write_all(data.as_bytes())?;
    file.sync_all()?;
    drop(file);
    fs::rename(temp, report.join(name))
}

fn entry_on_disk(image: &Path, name: &str, present: bool) -> io::Result<()> {
    let path = image.join("Windows").join("INF").join(name);
    match fs::symlink_metadata(&path) {
        Ok(metadata) if present && metadata.is_file() => Ok(()),
        Err(error) if !present && error.kind() == io::ErrorKind::NotFound => Ok(()),
        _ => Err(invalid(format!("unexpected offline INF state at {}", path.display()))),
    }
}

pub(crate) fn service(
    image: &Path,
    media: &Path,
    action: Action<'_>,
    mut dism: impl FnMut(&Path, &str, Dism<'_>) -> io::Result<u32>,
) -> io::Result<()> {
    if !image.join("Windows/System32/Config/SYSTEM").is_file() {
        return Err(invalid("target has no offline Windows SYSTEM hive"));
    }
    let report = image.join("OSVGPU-Offline");
    let mut run = |step: &str, operation| {
        let code = dism(&report, step, operation)?;
        if operation != Dism::Inventory {
            record(&report, &format!("{step}-exit.txt"), &format!("{code}\r\n"))?;
        }
        if code != 0 {
            return Err(io::Error::other(format!("DISM {step} exited with {code}")));
        }
        Ok(())
    };
    let read = |step: &str| inventory(&report.join(format!("{step}.txt")));

    match action {
        Action::Stage { old } => {
            entry_on_disk(image, &old, true)?;
            let inf = media.join("wddm").join(INF);
            if !inf.is_file() {
                return Err(invalid("package media lacks wddm\\osvgpu-wddm.inf"));
            }
            fs::create_dir(&report)?;
            fs::create_dir(report.join("scratch"))?;
            run("before", Dism::Inventory)?;
            check_entry(&read("before")?, &old, None, true)?;
            run("add", Dism::Add(&inf))?;
            run("after", Dism::Inventory)?;
            check_entry(&read("after")?, &old, None, true)?;
            record(&report, "stage-complete.txt", &format!("{old}\r\n"))
        }
        Action::Select {
            old,
            old_version,
            new,
            new_version,
        } => {
            entry_on_disk(image, &old, true)?;
            entry_on_disk(image, &new, true)?;
            if bounded_read(&report.join("stage-complete.txt"))? != format!("{old}\r\n").as_bytes()
                || bounded_read(&report.join("add-exit.txt"))? != b"0\r\n"
                || !report.join("scratch").is_dir()
            {
                return Err(invalid("a completed staging operation is required"));
            }
            let check_both = |table: &str| {
                check_entry(table, &old, Some(old_version), true)?;
                check_entry(table, &new, Some(new_version), true)
            };
            let original = read("before")?;
            check_entry(&original, &old, Some(old_version), true)?;
            check_entry(&original, &new, None, false)?;
            check_both(&read("after")?)?;

            // Exclusive, persistent claim. An interrupted or failed selection
            // leaves it in place so the child is never serviced twice.
            File::create_new(report.join("select-started.txt"))?.sync_all()?;
            run("select-before", Dism::Inventory)?;
            check_both(&read("select-before")?)?;
            run("remove", Dism::Remove(&old))?;
            run("select-after", Dism::Inventory)?;
            entry_on_disk(image, &old, false)?;
            entry_on_disk(image, &new, true)?;
            let final_table = read("select-after")?;
            check_entry(&final_table, &old, None, false)?;
            check_entry(&final_table, &new, Some(new_version), true)?;
            record(&report, "select-complete.txt", &format!("{new} {new_version}\r\n"))
        }
    }
}

#[cfg(test)]
mod tests;
