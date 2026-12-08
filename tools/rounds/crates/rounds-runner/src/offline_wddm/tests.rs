use super::*;
use std::path::PathBuf;
use std::sync::atomic::{AtomicUsize, Ordering};

const BASE: &str = "Oem4.inf | osvgpu-wddm.inf | No | Display | OSVGPU | 11/19/2026 | 2026.11.19.336\r\n";
const NEW: &str = "oem8.inf | osvgpu-wddm.inf | No | Display | OSVGPU | 11/19/2026 | 2026.11.19.348\r\n";
const EXTENSION: &str = "oem5.inf | osvgpu-extension.inf | No | Extension | OSVGPU | 11/19/2026 | 2026.11.19.336\r\n";
const SELECT: &[&str] = &["OEM4.INF", "2026.11.19.336", "oem8.inf", "2026.11.19.348"];

struct Fixture {
    image: PathBuf,
    media: PathBuf,
    steps: Vec<String>,
    current: String,
    add_exit: u32,
}

impl Fixture {
    fn new() -> Self {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let root = std::env::temp_dir().join(format!(
            "rounds-winpe-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed),
        ));
        fs::create_dir(&root).unwrap();
        let image = root.join("image");
        let media = root.join("package");
        fs::create_dir_all(image.join("Windows/System32/Config")).unwrap();
        fs::create_dir_all(image.join("Windows/INF")).unwrap();
        fs::create_dir_all(media.join("wddm")).unwrap();
        for path in [
            image.join("Windows/System32/Config/SYSTEM"),
            image.join("Windows/INF/oem4.inf"),
            image.join("Windows/INF/oem5.inf"),
            media.join("wddm").join(INF),
        ] {
            File::create_new(path).unwrap();
        }
        Self {
            image,
            media,
            steps: Vec::new(),
            current: [BASE, EXTENSION].concat(),
            add_exit: 0,
        }
    }

    fn report(&self, name: &str) -> PathBuf {
        self.image.join("OSVGPU-Offline").join(name)
    }

    fn run(&mut self, args: &[&str]) -> io::Result<()> {
        service(
            &self.image.clone(),
            &self.media.clone(),
            Action::parse(args)?,
            |report, step, operation| {
                self.steps.push(step.to_owned());
                match operation {
                    Dism::Inventory => fs::write(report.join(format!("{step}.txt")), &self.current)?,
                    Dism::Add(inf) => {
                        assert_eq!(inf, self.media.join("wddm").join(INF));
                        if self.add_exit != 0 {
                            return Ok(self.add_exit);
                        }
                        File::create_new(self.image.join("Windows/INF/oem8.inf"))?;
                        self.current.push_str(NEW);
                    }
                    Dism::Remove(inf) => {
                        assert_eq!(inf, "oem4.inf");
                        fs::remove_file(self.image.join("Windows/INF").join(inf))?;
                        self.current = self.current.replace(BASE, "");
                    }
                }
                Ok(0)
            },
        )
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(self.image.parent().unwrap()).unwrap();
    }
}

#[test]
fn stages_then_selects_exact_published_inf() {
    let mut fixture = Fixture::new();
    fixture.run(&["oem4.inf"]).unwrap();
    fixture.run(SELECT).unwrap();
    assert_eq!(
        fixture.steps,
        ["before", "add", "after", "select-before", "remove", "select-after"]
    );
    assert_eq!(
        fs::read_to_string(fixture.report("select-complete.txt")).unwrap(),
        "oem8.inf 2026.11.19.348\r\n"
    );
    assert!(fixture.image.join("Windows/INF/oem5.inf").is_file());
    assert!(fixture.run(SELECT).is_err());
    assert_eq!(fixture.steps.len(), 6);
}

#[test]
fn rejects_stale_live_inventory_before_removal() {
    let mut fixture = Fixture::new();
    fixture.run(&["oem4.inf"]).unwrap();
    fixture.current = fixture.current.replace(".348", ".349");
    assert!(fixture.run(SELECT).is_err());
    assert_eq!(fixture.steps.last().unwrap(), "select-before");
    assert!(fixture.image.join("Windows/INF/oem4.inf").is_file());
    assert!(!fixture.report("select-complete.txt").exists());
    fixture.current = fixture.current.replace(".349", ".348");
    assert!(fixture.run(SELECT).is_err());
    assert_eq!(fixture.steps.len(), 4);
}

#[test]
fn rejects_preexisting_candidate_before_removal() {
    let mut fixture = Fixture::new();
    fixture.run(&["oem4.inf"]).unwrap();
    fs::write(fixture.report("before.txt"), [BASE, NEW, EXTENSION].concat()).unwrap();
    assert!(fixture.run(SELECT).is_err());
    assert_eq!(fixture.steps, ["before", "add", "after"]);
}

#[test]
fn preserves_failed_add_and_refuses_retry() {
    let mut fixture = Fixture::new();
    fixture.add_exit = 5;
    assert!(fixture.run(&["oem4.inf"]).is_err());
    assert_eq!(fs::read_to_string(fixture.report("add-exit.txt")).unwrap(), "5\r\n");
    assert!(fixture.run(&["oem4.inf"]).is_err());
    assert!(fixture.run(SELECT).is_err());
    assert_eq!(fixture.steps, ["before", "add"]);
}

#[test]
fn rejects_malformed_and_duplicate_inventory_rows() {
    for row in [
        BASE.repeat(2),
        BASE.replace("| Display |", "| |"),
        BASE.replace("Oem4.inf", "Oem4.inf extra"),
        BASE.replace("osvgpu-wddm.inf", "unrelated.inf"),
        format!("{} | extra", BASE.trim_end()),
    ] {
        assert!(check_entry(&row, "oem4.inf", None, true).is_err(), "{row}");
    }
}

#[test]
fn accepts_utf16le_inventory() {
    let fixture = Fixture::new();
    let path = fixture.image.join("inventory.txt");
    let bytes: Vec<_> = [0xfeff]
        .into_iter()
        .chain(BASE.encode_utf16())
        .flat_map(u16::to_le_bytes)
        .collect();
    fs::write(&path, bytes).unwrap();
    assert_eq!(inventory(&path).unwrap(), BASE);
}

#[test]
fn validates_operands() {
    assert_eq!(drive("c:").unwrap(), b'C');
    for invalid_drive in ["C:\\", "CC:", "1:", "\\\\disk"] {
        assert!(drive(invalid_drive).is_err());
    }
    for invalid_name in ["../oem4.inf", "oem.inf", "oem4.inf:stream", "oem4.inf /ForceUnsigned"] {
        assert!(Action::parse(&[invalid_name]).is_err());
    }
    assert!(Action::parse(&["oem4.inf", "2026.11.19.336", "OEM4.INF", "2026.11.19.348"]).is_err());
}
