use super::lifecycle::{Journal, refuse, slot_dir};
use super::{Commands, custody_taken, output, runner_domain_xml, slot_define_argv, status};
use serde_json::{Value, json};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Write};
use std::path::Path;

pub(super) fn write_new(path: &Path, bytes: &[u8]) -> io::Result<()> {
    let mut file = OpenOptions::new().create_new(true).write(true).open(path)?;
    file.write_all(bytes)?;
    file.sync_all()?;
    File::open(path.parent().unwrap())?.sync_all()
}

pub fn define_slot(
    root: &Path,
    commands: &mut impl Commands,
    journal: &mut Journal,
    slot: &str,
    job: &str,
) -> io::Result<Value> {
    slot_define_argv(slot, job)?;
    if !custody_taken(&journal.state) {
        return Err(refuse("custody not taken (10.2)"));
    }
    let config: Value = serde_json::from_slice(&fs::read(root.join("config.json"))?)?;
    let mdev = config["slots"][slot]["mdev"]
        .as_str()
        .ok_or_else(|| refuse("slot is not configured"))?;
    if !output(commands, &["mdevctl", "list", "-d"])?
        .lines()
        .any(|line| line.split_whitespace().next() == Some(mdev))
    {
        return Err(refuse("slot mdev is not defined"));
    }
    if journal
        .state
        .get(&format!("slot/{slot}"))
        .is_none_or(|entry| !super::live(entry))
    {
        return Err(refuse("slot has no live definition in the ledger"));
    }
    let checked = status(commands, &journal.state, slot)?;
    if checked.domain_state != "shut off" || checked.child.is_some() {
        return Err(refuse("slot must be shut off and child-free"));
    }
    let domain = format!("vgpu-round-{slot}");
    let uuid = output(commands, &["virsh", "domuuid", &domain])?;
    let uuid = uuid.trim();
    let before = output(commands, &["virsh", "dumpxml", "--inactive", &domain])?;
    let after = runner_domain_xml(&before)?;
    for xml in [&before, &after] {
        let doc = roxmltree::Document::parse(xml).map_err(io::Error::other)?;
        let field = |tag| {
            doc.root_element()
                .children()
                .find(|node| node.has_tag_name(tag))
                .and_then(|node| node.text())
        };
        if uuid.is_empty() || field("uuid") != Some(uuid) || field("name") != Some(&domain) {
            return Err(io::Error::other("slot definition changed domain name or UUID"));
        }
    }
    let id = format!("evidence/jobs/{job}");
    let job_evidence = root.join(&id);
    let evidence = job_evidence.join(slot).join("define");
    let track = journal.state.get(&id).is_none_or(|entry| !super::live(entry));
    if track {
        journal.append("evidence", &id, "intent", json!({"paths":[job_evidence]}))?;
    }
    fs::create_dir_all(&evidence)?;
    write_new(&evidence.join("before.xml"), before.as_bytes())?;
    write_new(&evidence.join("after.xml"), after.as_bytes())?;
    let temp = slot_dir(root, slot)?.join("domain.xml.tmp");
    write_new(&temp, after.as_bytes())?;
    let defined = output(commands, &["virsh", "define", temp.to_str().unwrap()]);
    fs::remove_file(temp)?;
    defined?;
    if output(commands, &["virsh", "domuuid", &domain])?.trim() != uuid {
        return Err(io::Error::other("libvirt changed the slot UUID"));
    }
    if track {
        journal.append("evidence", &id, "created", json!({}))?;
    }
    Ok(json!({
        "slot":slot,"domain":domain,"uuid":uuid,"defined":"redefined",
        "xml_sha256_before":crate::sha256(before.as_bytes())?,
        "xml_sha256_after":crate::sha256(after.as_bytes())?
    }))
}
