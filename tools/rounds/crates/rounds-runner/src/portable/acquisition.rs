use crate::{Failure, bad};
use rounds_core::runner_session::ErrorCode;
use roxmltree::{Document, Node};
use serde::Serialize;
use std::collections::{BTreeMap, BTreeSet};

pub const UPLOAD_KEY: &str = r"SYSTEM\CurrentControlSet\Control\WMI\Autologger\osvgpu-upload";
pub const UPLOAD_PROVIDER: &str = "{922f7743-a85b-4eb7-8eed-918618c46065}";
pub const UPLOAD_GUID: &str = "{6c1a7b0e-52f4-4d0b-9a57-0f6a3f1b2c9d}";
pub const UPLOAD_ETL: &str = r"C:\ProgramData\osvgpu\upload.etl";

pub fn binary_receipt(values: &serde_json::Value) -> Result<BTreeMap<String, String>, Failure> {
    let mut out = BTreeMap::new();
    for row in values["values"]
        .as_array()
        .ok_or_else(|| bad("missing registry values"))?
    {
        let name = row["name"].as_str().ok_or_else(|| bad("missing registry value name"))?;
        let hex = row["value"]
            .as_str()
            .filter(|_| row["type"] == "REG_BINARY")
            .ok_or_else(|| Failure::new(ErrorCode::ToolFailed, format!("Not REG_BINARY: {name}")))?;
        out.insert(name.into(), hex.into());
    }
    Ok(out)
}

fn tool_failure(message: &str) -> Failure {
    Failure::new(ErrorCode::ToolFailed, message)
}

pub fn published_inf(name: &str) -> bool {
    name.to_ascii_lowercase()
        .strip_prefix("oem")
        .and_then(|s| s.strip_suffix(".inf"))
        .is_some_and(|s| !s.is_empty() && s.bytes().all(|b| b.is_ascii_digit()))
}

pub fn package_payload(inf: &str, catalog: &str) -> Result<BTreeSet<String>, Failure> {
    let mut in_payload = false;
    let mut has_catalog = false;
    let mut payload = BTreeSet::new();
    for line in inf.lines() {
        let entry = line.split(';').next().unwrap_or("").trim().to_ascii_lowercase();
        if entry.is_empty() {
            continue;
        }
        if let Some(section) = entry.strip_prefix('[').and_then(|s| s.strip_suffix(']')) {
            if section.starts_with("sourcedisksfiles.") {
                return Err(tool_failure("decorated SourceDisksFiles is unsupported"));
            }
            in_payload = section == "sourcedisksfiles";
            continue;
        }
        if let Some((name, value)) = entry.split_once('=') {
            let (name, value) = (name.trim(), value.trim());
            if name == "catalogfile.ntamd64" && value == catalog {
                has_catalog = true;
            }
            if in_payload
                && value == "1"
                && !name.is_empty()
                && !name.ends_with('.')
                && name.bytes().all(|b| b.is_ascii_alphanumeric() || b"_.-".contains(&b))
            {
                payload.insert(name.into());
                continue;
            }
        }
        if in_payload {
            return Err(tool_failure("unsupported SourceDisksFiles entry"));
        }
    }
    if !has_catalog || payload.is_empty() {
        return Err(tool_failure("missing catalog or payload in media INF"));
    }
    Ok(payload)
}

fn children<'a, 'input>(node: Node<'a, 'input>, tag: &'static str) -> impl Iterator<Item = Node<'a, 'input>> {
    node.children().filter(move |child| child.has_tag_name(tag))
}

fn leaf_matches(node: Node<'_, '_>, instance: &str) -> bool {
    !node.children().any(|child| child.is_element()) && node.text().is_some_and(|s| s.eq_ignore_ascii_case(instance))
}

#[derive(Clone, Copy)]
pub enum EventMatch<'a> {
    Instance(&'a str),
    Removal(&'a str),
    Candidate,
}

fn events(xml: &str) -> Result<Option<Document<'_>>, Failure> {
    if xml.trim().is_empty() {
        return Ok(None);
    }
    let doc = Document::parse(xml.trim_start_matches('\u{feff}'))
        .map_err(|error| Failure::new(ErrorCode::ToolFailed, format!("ParseError={error}")))?;
    let root = doc.root_element();
    if !root.has_tag_name("Events") || root.children().any(|n| n.is_element() && !n.has_tag_name("Event")) {
        return Err(tool_failure("ParseError=expected Events/Event XML"));
    }
    Ok(Some(doc))
}

pub fn pnp_channel<T>(channel: &str, stage: &str, result: Result<T, Failure>) -> Result<T, Failure> {
    result.map_err(|mut failure| {
        failure.message = format!("{channel} {stage}Error={}", failure.message);
        failure
    })
}

pub fn pnp_events<'a>(xml: &'a str, selection: EventMatch<'_>) -> Result<(usize, Vec<&'a str>), Failure> {
    let Some(doc) = events(xml)? else {
        return Ok((0, Vec::new()));
    };
    let mut scanned = 0;
    let mut matched = Vec::new();
    for event in children(doc.root_element(), "Event") {
        scanned += 1;
        let data = children(event, "EventData").flat_map(|node| children(node, "Data"));
        let keep = match selection {
            EventMatch::Candidate => true,
            EventMatch::Removal(instance) => data
                .filter(|field| field.attribute("Name") == Some("DeviceInstanceId"))
                .any(|field| leaf_matches(field, instance)),
            EventMatch::Instance(instance) => data
                .chain(children(event, "UserData").flat_map(|node| node.descendants().skip(1).filter(Node::is_element)))
                .any(|field| leaf_matches(field, instance)),
        };
        if keep {
            // The XML document was parsed from the same slice except for a possible BOM.
            matched.push(&xml.trim_start_matches('\u{feff}')[event.range()]);
        }
    }
    Ok((scanned, matched))
}

#[derive(Debug, Serialize, PartialEq, Eq)]
pub struct Image {
    pid: u32,
    image: String,
    loaded: bool,
}

pub fn d3d_images(xml: &str, pids: &[u32]) -> Result<Vec<Image>, Failure> {
    let Some(doc) = events(xml)? else {
        return Ok(Vec::new());
    };
    let mut images = Vec::new();
    for event in children(doc.root_element(), "Event") {
        let Some(system) = children(event, "System").next() else {
            continue;
        };
        let provider = children(system, "Provider")
            .next()
            .and_then(|node| node.attribute("Guid"));
        if !provider.is_some_and(|guid| guid.eq_ignore_ascii_case("{22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716}")) {
            continue;
        }
        let loaded = match children(system, "EventID").next().and_then(|node| node.text()) {
            Some("5") => true,
            Some("6") => false,
            _ => continue,
        };
        let field = |name| {
            children(event, "EventData")
                .flat_map(|node| children(node, "Data"))
                .find(|node| node.attribute("Name") == Some(name))
                .and_then(|node| node.text())
        };
        let pid = field("ProcessID")
            .and_then(|value| value.parse().ok())
            .ok_or_else(|| tool_failure("image event missing numeric ProcessID"))?;
        if pids.contains(&pid) {
            let name = field("ImageName").ok_or_else(|| tool_failure("image event missing ImageName"))?;
            images.push(Image {
                pid,
                image: name.into(),
                loaded,
            });
        }
    }
    Ok(images)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    const INSTANCE: &str = r"PCI\VEN_10DE&DEV_26B1\test";
    // The five XML observations from the legacy PowerShell regression's ok case.
    const PNP: &str = r#"<Events xmlns="http://schemas.microsoft.com/win/2004/08/events/event">
<Event><System><EventRecordID>71</EventRecordID></System><EventData><Data>pci\ven_10de&amp;dev_26b1\test</Data><Data>0xc0000001</Data></EventData></Event>
<Event><System><EventRecordID>72</EventRecordID></System><UserData><Detail><Instance>pci\ven_10de&amp;dev_26b1\test</Instance></Detail></UserData></Event>
<Event><System><EventRecordID>73</EventRecordID></System><EventData><Data>prefixpci\ven_10de&amp;dev_26b1\test</Data></EventData></Event>
<Event><System><EventRecordID>74</EventRecordID></System><EventData><Data>pci\ven_10de&amp;dev_26b1\test0</Data></EventData></Event>
<Event><System><EventRecordID>75</EventRecordID><Computer>pci\ven_10de&amp;dev_26b1\test</Computer></System></Event>
</Events>"#;

    #[test]
    fn ok() {
        let (scanned, matched) = pnp_events(PNP, EventMatch::Instance(INSTANCE)).unwrap();
        assert_eq!(scanned, 5);
        assert_eq!(matched.len(), 2);
        assert!(matched[0].contains("<EventRecordID>71"));
        assert!(matched[1].contains("<EventRecordID>72"));
        assert_eq!(pnp_events(PNP, EventMatch::Removal(INSTANCE)).unwrap().1.len(), 0);
        assert_eq!(
            pnp_events("<Events/>", EventMatch::Instance(INSTANCE)).unwrap(),
            (0, vec![])
        );
        assert_eq!(pnp_events(PNP, EventMatch::Candidate).unwrap().1.len(), 5);
    }

    #[test]
    fn metadata() {
        let failure = pnp_channel::<()>(
            "Configuration",
            "Metadata",
            Err(Failure::new(ErrorCode::AccessDenied, "metadata denied")),
        )
        .unwrap_err();
        assert_eq!(failure.code, ErrorCode::AccessDenied);
        assert_eq!(failure.message, "Configuration MetadataError=metadata denied");
    }

    #[test]
    fn query() {
        let failure = pnp_channel::<()>(
            "Configuration",
            "Query",
            Err(Failure::new(ErrorCode::AccessDenied, "query denied")),
        )
        .unwrap_err();
        assert_eq!(failure.code, ErrorCode::AccessDenied);
        assert_eq!(failure.message, "Configuration QueryError=query denied");
    }

    #[test]
    fn parse() {
        assert!(pnp_events("<broken", EventMatch::Instance(INSTANCE)).is_err());
    }

    #[test]
    fn binary_capture_rejects_non_binary_even_if_its_value_is_a_string() {
        let mut rows = json!({"values":[{"name":"foo","type":"REG_BINARY","value":"00ff"}]});
        assert_eq!(binary_receipt(&rows).unwrap()["foo"], "00ff");
        rows["values"][0]["type"] = json!("REG_SZ");
        assert!(binary_receipt(&rows).is_err());
    }

    #[test]
    fn package_requires_flat_payload_and_oem_identity() {
        let inf = "[Version]\nCatalogFile.NTamd64=osvgpu-wgl.cat\n[SourceDisksFiles]\nosvgpu-gl-icd.dll=1\n";
        assert!(
            package_payload(inf, "osvgpu-wgl.cat")
                .unwrap()
                .contains("osvgpu-gl-icd.dll")
        );
        assert!(
            package_payload(
                &inf.replace("[SourceDisksFiles]", "[SourceDisksFiles.amd64]"),
                "osvgpu-wgl.cat"
            )
            .is_err()
        );
        assert!(
            package_payload(
                &inf.replace("osvgpu-gl-icd.dll", r"..\osvgpu-gl-icd.dll"),
                "osvgpu-wgl.cat"
            )
            .is_err()
        );
        assert!(published_inf("OEM10.INF"));
        assert!(!published_inf("oem.inf"));
    }

    #[test]
    fn image_load_and_unload_use_payload_pid_in_order() {
        let event = |id, pid| {
            format!(
                r#"<Event><System><Provider Guid="{{22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716}}"/><EventID>{id}</EventID><Execution ProcessID="34"/></System><EventData><Data Name="ProcessID">{pid}</Data><Data Name="ImageName">osvgpu-wddm-umd.dll</Data></EventData></Event>"#
            )
        };
        let xml = format!("<Events>{}{}{}</Events>", event(5, 12), event(5, 34), event(6, 12));
        let images = d3d_images(&xml, &[12]).unwrap();
        assert_eq!(
            images.iter().map(|image| (image.pid, image.loaded)).collect::<Vec<_>>(),
            [(12, true), (12, false)]
        );
    }
}
