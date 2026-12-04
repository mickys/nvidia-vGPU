use super::lifecycle::{Journal, refuse, slot_dir};
use super::{Commands, custody_taken, output, runner_domain_xml, slot_define_argv, status};
use roxmltree::{Document, Node};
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
    let intended = runner_domain_xml(&before)?;
    check_identity(
        Document::parse(&before).map_err(io::Error::other)?.root_element(),
        &domain,
        uuid,
    )?;
    let intended_xml = Document::parse(&intended).map_err(io::Error::other)?;
    let id = format!("evidence/jobs/{job}");
    let job_evidence = root.join(&id);
    let evidence = job_evidence.join(slot).join("define");
    let track = journal.state.get(&id).is_none_or(|entry| !super::live(entry));
    if track {
        journal.append("evidence", &id, "intent", json!({"paths":[job_evidence]}))?;
    }
    fs::create_dir_all(&evidence)?;
    write_new(&evidence.join("before.xml"), before.as_bytes())?;
    let temp = slot_dir(root, slot)?.join("domain.xml.tmp");
    write_new(&temp, intended.as_bytes())?;
    let defined = output(commands, &["virsh", "define", temp.to_str().unwrap()]);
    fs::remove_file(temp)?;
    defined?;
    let after = output(commands, &["virsh", "dumpxml", "--inactive", &domain])?;
    write_new(&evidence.join("after.xml"), after.as_bytes())?;
    if track {
        journal.append("evidence", &id, "created", json!({}))?;
    }
    let actual_xml = Document::parse(&after).map_err(io::Error::other)?;
    check_identity(actual_xml.root_element(), &domain, uuid)?;
    let mut runners = actual_xml
        .root_element()
        .children()
        .filter(|node| node.has_tag_name("devices"))
        .flat_map(|devices| devices.children())
        .filter(|node| node.has_tag_name("channel"))
        .filter(|channel| {
            channel
                .children()
                .any(|target| target.has_tag_name("target") && target.attribute("name") == Some("org.osvgpu.runner.0"))
        });
    if !runners.next().is_some_and(|channel| {
        channel
            .children()
            .any(|address| address.has_tag_name("address") && address.attribute("port") == Some("2"))
    }) || runners.next().is_some()
    {
        return Err(io::Error::other(
            "inactive slot definition must have exactly one runner channel at port 2",
        ));
    }
    if !same_definition(intended_xml.root_element(), actual_xml.root_element()) {
        return Err(io::Error::other(
            "inactive slot definition differs from the submitted definition",
        ));
    }
    Ok(json!({
        "slot":slot,"domain":domain,"uuid":uuid,"defined":"redefined",
        "xml_sha256_before":crate::sha256(before.as_bytes())?,
        "xml_sha256_after":crate::sha256(after.as_bytes())?
    }))
}

fn check_identity(domain_xml: Node<'_, '_>, domain: &str, uuid: &str) -> io::Result<()> {
    let field = |tag| {
        domain_xml
            .children()
            .find(|node| node.has_tag_name(tag))
            .and_then(|node| node.text())
    };
    if uuid.is_empty() || field("uuid") != Some(uuid) || field("name") != Some(domain) {
        return Err(io::Error::other("slot definition changed domain name or UUID"));
    }
    Ok(())
}

// Compare the parsed definitions so XML formatting and attribute order do not
// affect validation. This also checks the number and addresses of the channels.
fn same_definition(expected: Node<'_, '_>, actual: Node<'_, '_>) -> bool {
    if expected.is_text() {
        return actual.is_text() && expected.text() == actual.text();
    }
    expected.tag_name() == actual.tag_name()
        && expected.attributes().len() == actual.attributes().len()
        && expected.attributes().all(|attr| {
            actual.attributes().any(|other| {
                attr.namespace() == other.namespace() && attr.name() == other.name() && attr.value() == other.value()
            })
        })
        && {
            let significant = |node: &Node<'_, '_>| {
                node.is_element() || (node.is_text() && node.text().is_some_and(|text| !text.trim().is_empty()))
            };
            let mut expected = expected.children().filter(significant);
            let mut actual = actual.children().filter(significant);
            loop {
                match (expected.next(), actual.next()) {
                    (Some(a), Some(b)) if same_definition(a, b) => {}
                    (None, None) => break true,
                    _ => break false,
                }
            }
        }
}
