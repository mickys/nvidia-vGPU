use super::admission::PARTITION;
use super::lifecycle::{Journal, check_cancel, refuse, release, slot_dir};
use super::{Commands, Ledger, custody_taken, output, runner_domain_xml, slot_define_argv, status};
use roxmltree::{Document, Node};
use serde_json::{Value, json};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Write};
use std::path::{Path, PathBuf};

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
    let vcpus = config["vcpus"]
        .as_u64()
        .filter(|&count| count > 0)
        .ok_or_else(|| refuse("config vcpus must be a positive integer"))?;
    let admission = &config["admission"];
    let (Some(period), Some(quota)) = (admission["cpu_period"].as_u64(), admission["cpu_quota"].as_u64()) else {
        return Err(refuse("missing or invalid admission CPU period or quota"));
    };
    if period == 0 || quota == 0 {
        return Err(refuse("missing or invalid admission CPU period or quota"));
    }
    let required = vcpus
        .checked_add(1)
        .and_then(|count| count.checked_mul(4))
        .and_then(|count| count.checked_mul(period));
    if required.is_none_or(|required| required > quota) {
        return Err(refuse("configured vcpus exceed the admission CPU quota for four slots"));
    }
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
    if checked.domain_state != "shut off" {
        return Err(refuse("slot must be shut off and child-free"));
    }
    if journal
        .state
        .get(&format!("stop-hold/{slot}"))
        .is_some_and(|hold| hold["op"] == "held")
    {
        return Err(refuse("slot is quarantined"));
    }
    let domain = format!("vgpu-round-{slot}");
    let uuid = output(commands, &["virsh", "domuuid", &domain])?;
    let uuid = uuid.trim();
    let before = output(commands, &["virsh", "dumpxml", "--inactive", &domain])?;
    let intended = slot_partition(slot_vcpus(runner_domain_xml(&before)?, vcpus)?)?;
    check_identity(
        Document::parse(&before).map_err(io::Error::other)?.root_element(),
        &domain,
        uuid,
    )?;
    let intended_xml = Document::parse(&intended).map_err(io::Error::other)?;
    let id = format!("evidence/jobs/{job}");
    let job_evidence = root.join(&id);
    let evidence = job_evidence.join(slot).join("define");
    let temp = available_xml(root, &journal.state, slot)?;
    let track = journal.state.get(&id).is_none_or(|entry| !super::live(entry));
    if track {
        journal.append(
            "evidence",
            &id,
            "intent",
            json!({"paths":[job_evidence], "define_xml":temp}),
        )?;
    }
    let mut child_released = None;
    let mut record = || -> io::Result<String> {
        fs::create_dir_all(&evidence)?;
        write_new(&evidence.join("before.xml"), before.as_bytes())?;
        if checked.child.is_some() {
            child_released = Some(release(commands, root, journal, slot, &[], false)?);
            if track {
                journal.append("evidence", &id, "intent", json!({"child_released":child_released}))?;
            }
        }
        let after = redefine(commands, &domain, &temp, &intended)?;
        write_new(&evidence.join("after.xml"), after.as_bytes())?;
        Ok(after)
    };
    let after = match record() {
        Ok(after) => after,
        Err(error) => {
            if track {
                let pending = temp.symlink_metadata().is_ok().then_some(&temp);
                journal.append(
                    "evidence",
                    &id,
                    "failed",
                    json!({"keep":job_evidence.is_dir(), "define_xml":pending}),
                )?;
            }
            return Err(error);
        }
    };
    if track {
        journal.append("evidence", &id, "created", json!({"define_xml":null}))?;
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
        "slot":slot,"domain":domain,"uuid":uuid,"defined":"redefined","child_released":child_released,
        "xml_sha256_before":crate::sha256(before.as_bytes())?,
        "xml_sha256_after":crate::sha256(after.as_bytes())?
    }))
}

fn slot_vcpus(mut xml: String, count: u64) -> io::Result<String> {
    let document = Document::parse(&xml).map_err(io::Error::other)?;
    let mut elements = document
        .root_element()
        .children()
        .filter(|node| node.has_tag_name("vcpu"));
    let text = elements.next().and_then(|element| {
        let mut children = element.children();
        children
            .next()
            .filter(|node| node.is_text() && children.next().is_none())
    });
    let text = text
        .filter(|_| elements.next().is_none())
        .ok_or_else(|| refuse("inactive XML must contain one top-level vcpu count"))?;
    let mut edits = Vec::new();
    if text.text().and_then(|value| value.trim().parse::<u64>().ok()) != Some(count) {
        edits.push((text.range(), count.to_string()));
    }
    // libvirt rejects a topology whose product differs from the vcpu count, so a single
    // socket/die/cluster/thread topology follows the count through `cores`.
    let topologies: Vec<_> = document
        .root_element()
        .children()
        .filter(|node| node.has_tag_name("cpu"))
        .flat_map(|cpu| cpu.children())
        .filter(|node| node.has_tag_name("topology"))
        .collect();
    match topologies.as_slice() {
        [] => (),
        [topology] => {
            let single = ["sockets", "dies", "clusters", "threads"]
                .iter()
                .all(|name| topology.attribute(*name).is_none_or(|value| value == "1"));
            let cores = topology
                .attribute_node("cores")
                .filter(|_| single)
                .ok_or_else(|| refuse("slot CPU topology must be one socket, die and thread with a cores count"))?;
            if cores.value().parse::<u64>().ok() != Some(count) {
                edits.push((cores.range_value(), count.to_string()));
            }
        }
        _ => return Err(refuse("inactive XML must contain at most one CPU topology")),
    }
    edits.sort_by_key(|(range, _)| std::cmp::Reverse(range.start));
    for (range, value) in edits {
        xml.replace_range(range, &value);
    }
    Ok(xml)
}

fn slot_partition(mut xml: String) -> io::Result<String> {
    let document = Document::parse(&xml).map_err(io::Error::other)?;
    let domain = document.root_element();
    let mut resources = domain.children().filter(|node| node.has_tag_name("resource"));
    let (offset, markup) = if let Some(resource) = resources.next() {
        let mut partitions = resource.children().filter(|node| node.has_tag_name("partition"));
        let partition = partitions.next();
        if resources.next().is_some()
            || partitions.next().is_some()
            || partition.is_some_and(|node| node.text() != Some(PARTITION))
        {
            return Err(refuse(format!("slot resource must specify only partition {PARTITION}")));
        }
        if partition.is_some() {
            return Ok(xml);
        }
        let markup = format!("<partition>{PARTITION}</partition>");
        // Replace a self-closing resource with a resource containing the partition.
        let range = resource.range();
        if xml[range.clone()].ends_with("/>") {
            xml.replace_range(range.end - 2..range.end, &format!(">{markup}</resource>"));
            return Ok(xml);
        }
        (range.end - "</resource>".len(), markup)
    } else {
        let devices = domain
            .children()
            .find(|node| node.has_tag_name("devices"))
            .ok_or_else(|| io::Error::other("inactive domain XML lacks devices"))?;
        (
            devices.range().start,
            format!("<resource><partition>{PARTITION}</partition></resource>\n  "),
        )
    };
    xml.insert_str(offset, &markup);
    Ok(xml)
}

fn available_xml(root: &Path, state: &Ledger, slot: &str) -> io::Result<PathBuf> {
    let path = slot_dir(root, slot)?.join("domain.xml.tmp");
    if pending_defines(root, state).any(|(_, pending)| pending == path) {
        return Err(refuse("slot has a pending definition; run host gc"));
    }
    match path.symlink_metadata() {
        Ok(_) => Err(refuse("slot has a pending definition at domain.xml.tmp")),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(path),
        Err(error) => Err(error),
    }
}

fn redefine(commands: &mut impl Commands, domain: &str, temp: &Path, intended: &str) -> io::Result<String> {
    write_new(temp, intended.as_bytes())?;
    let defined = output(commands, &["virsh", "define", temp.to_str().unwrap()]);
    fs::remove_file(temp)?;
    File::open(temp.parent().unwrap())?.sync_all()?;
    defined?;
    output(commands, &["virsh", "dumpxml", "--inactive", domain])
}

pub fn plan_gc_defines(root: &Path, state: &Ledger) -> Vec<String> {
    pending_defines(root, state)
        .map(|(id, path)| gc_action(id, &path))
        .collect()
}

fn pending_defines<'a>(root: &'a Path, state: &'a Ledger) -> impl Iterator<Item = (&'a String, PathBuf)> {
    state
        .iter()
        .filter_map(|(id, event)| pending_xml(root, id, event).map(|path| (id, path)))
}

// The caller holds ledger.lock, which serializes GC with define and display.
pub fn gc_defines(root: &Path, journal: &mut Journal) -> io::Result<Vec<String>> {
    let pending = pending_defines(root, &journal.state)
        .map(|(id, path)| (id.clone(), path))
        .collect::<Vec<_>>();
    let mut recovered = Vec::new();
    for (id, temp) in pending {
        let slot_dir = temp.parent().unwrap();
        match fs::symlink_metadata(slot_dir) {
            Ok(_) => {
                super::lifecycle::fixed_dir(root, slot_dir)?;
                match fs::remove_file(&temp) {
                    Ok(()) => File::open(slot_dir)?.sync_all()?,
                    Err(error) if error.kind() == io::ErrorKind::NotFound => (),
                    Err(error) => return Err(error),
                }
            }
            Err(error) if error.kind() == io::ErrorKind::NotFound => (),
            Err(error) => return Err(error),
        }
        let kind = if id.starts_with("slot-display/") {
            "slot-display"
        } else {
            "evidence"
        };
        let keep = kind == "evidence" && root.join(&id).is_dir();
        journal.append(kind, &id, "failed", json!({"keep":keep, "define_xml":null}))?;
        recovered.push(gc_action(&id, &temp));
    }
    Ok(recovered)
}

fn gc_action(id: &str, path: &Path) -> String {
    format!("recover interrupted slot definition {id}: {}", path.display())
}

pub(super) fn pending_xml(root: &Path, id: &str, event: &Value) -> Option<PathBuf> {
    if !matches!(event["op"].as_str(), Some("intent" | "failed")) {
        return None;
    }
    let path = Path::new(event["define_xml"].as_str()?);
    let slot = super::SLOTS[1..]
        .iter()
        .find(|slot| path == root.join("slots").join(slot).join("domain.xml.tmp"))?;
    let owned = match event["kind"].as_str() {
        Some("evidence") => slot_define_argv(slot, id.strip_prefix("evidence/jobs/")?).is_ok(),
        Some("slot-display") => id.strip_prefix("slot-display/") == Some(*slot),
        _ => false,
    };
    owned.then(|| path.into())
}

pub fn display_slot(
    root: &Path,
    commands: &mut impl Commands,
    journal: &mut Journal,
    slot: &str,
    display: &str,
    cancelled: &impl Fn() -> bool,
) -> io::Result<Value> {
    if !custody_taken(&journal.state) {
        return Err(refuse("custody not taken (10.2)"));
    }
    let config: Value = serde_json::from_slice(&fs::read(root.join("config.json"))?)?;
    if config["slots"][slot]["mdev"].as_str().is_none() {
        return Err(refuse("slot is not configured"));
    }
    let domain = format!("vgpu-round-{slot}");
    if ![format!("slot/{slot}"), format!("domain/{domain}")]
        .iter()
        .all(|id| journal.state.get(id).is_some_and(super::live))
    {
        return Err(refuse("slot is not defined"));
    }
    let checked = status(commands, &journal.state, slot)?;
    if checked.domain_state != "shut off" {
        return Err(refuse("slot must be shut off"));
    }
    let uuid = output(commands, &["virsh", "domuuid", &domain])?;
    let before = output(commands, &["virsh", "dumpxml", "--inactive", &domain])?;
    let document = Document::parse(&before).map_err(io::Error::other)?;
    check_identity(document.root_element(), &domain, uuid.trim())?;
    let intended = display_xml(&before, document.root_element(), display)?;
    let temp = available_xml(root, &journal.state, slot)?;
    // Display has no job ID. Own just the staging file under the locked slot's key.
    let id = format!("slot-display/{slot}");
    check_cancel(cancelled)?;
    journal.append("slot-display", &id, "intent", json!({"define_xml":temp}))?;
    let result = (|| {
        let after = redefine(commands, &domain, &temp, &intended)?;
        let intended = Document::parse(&intended).map_err(io::Error::other)?;
        let actual = Document::parse(&after).map_err(io::Error::other)?;
        if !same_definition(intended.root_element(), actual.root_element()) {
            return Err(io::Error::other(
                "inactive slot display differs from the submitted definition",
            ));
        }
        Ok(())
    })();
    let pending = temp.symlink_metadata().is_ok().then_some(&temp);
    let op = if result.is_ok() { "removed" } else { "failed" };
    journal.append("slot-display", &id, op, json!({"define_xml":pending}))?;
    result?;
    Ok(json!({"message":format!("{slot}: redefined {domain} with display {display} (uuid {})", uuid.trim())}))
}

fn display_xml(xml: &str, domain: Node<'_, '_>, display: &str) -> io::Result<String> {
    let (video, attributes) = match display {
        "vga" => (
            concat!(
                "<video>\n",
                "      <model type='vga' vram='16384' heads='1' primary='yes'/>\n",
                "      <address type='pci' domain='0x0000' bus='0x00' slot='0x01' function='0x0'/>\n",
                "    </video>"
            ),
            " display='off'",
        ),
        "ramfb" => (
            "<video>\n      <model type='none'/>\n    </video>",
            " display='on' ramfb='on'",
        ),
        _ => return Err(io::Error::new(io::ErrorKind::InvalidInput, "expected vga or ramfb")),
    };
    let devices = domain.children().find(|node| node.has_tag_name("devices"));
    let unique = |tag, kind: Option<&str>| {
        let mut nodes = devices
            .into_iter()
            .flat_map(|node| node.children())
            .filter(|node| node.has_tag_name(tag) && kind.is_none_or(|kind| node.attribute("type") == Some(kind)));
        let node = nodes.next().filter(|_| nodes.next().is_none());
        node.ok_or_else(|| io::Error::other(format!("expected exactly one {tag} in inactive XML")))
    };
    let old_video = unique("video", None::<&str>)?;
    let mdev = unique("hostdev", Some("mdev"))?;
    // Edit only the video element and the mediated device's display attributes.
    let mut tag = String::new();
    tag.push_str("<hostdev");
    for attr in mdev
        .attributes()
        .filter(|attr| !matches!(attr.name(), "display" | "ramfb"))
    {
        tag.push(' ');
        tag.push_str(&xml[attr.range()]);
    }
    tag.push_str(attributes);
    tag.push('>');
    let start = mdev.range().start;
    let end = mdev
        .attributes()
        .next_back()
        .map_or(start + "<hostdev".len(), |attr| attr.range().end);
    let end = end + xml[end..mdev.range().end].find('>').unwrap() + 1;
    let mut edits = [(old_video.range(), video), (start..end, tag.as_str())];
    edits.sort_by_key(|(range, _)| std::cmp::Reverse(range.start));
    let mut result = xml.to_owned();
    for (range, replacement) in edits {
        result.replace_range(range, replacement);
    }
    Ok(result)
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
            // Libvirt may emit the top-level resource at a different position.
            let resource = |node: &Node<'_, '_>| node.has_tag_name("resource");
            let is_domain = expected.parent().is_some_and(|node| node.is_root()) && expected.has_tag_name("domain");
            if is_domain {
                let mut expected = expected.children().filter(resource);
                let mut actual = actual.children().filter(resource);
                loop {
                    match (expected.next(), actual.next()) {
                        (Some(a), Some(b)) if same_definition(a, b) => {}
                        (None, None) => break,
                        _ => return false,
                    }
                }
            }
            let ordered = |node: &Node<'_, '_>| significant(node) && !(is_domain && resource(node));
            let mut expected = expected.children().filter(ordered);
            let mut actual = actual.children().filter(ordered);
            loop {
                match (expected.next(), actual.next()) {
                    (Some(a), Some(b)) if same_definition(a, b) => {}
                    (None, None) => break true,
                    _ => break false,
                }
            }
        }
}
