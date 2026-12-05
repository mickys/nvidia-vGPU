use super::{SystemEvent, Timed, Value, invalid, json};
use roxmltree::{Document, Node};
use std::io;
use std::ops::RangeInclusive;

type Faults = (Vec<Timed<Value>>, Vec<Timed<SystemEvent>>);

fn child<'a, 'input>(node: Node<'a, 'input>, tag: &str) -> Option<Node<'a, 'input>> {
    node.children().find(|child| child.has_tag_name(tag))
}

fn source<'a>(event: Node<'a, '_>) -> io::Result<(&'a str, u32, u64)> {
    let bad = || invalid("invalid DWM event system properties");
    let system = child(event, "System").ok_or_else(bad)?;
    let source = child(system, "Provider")
        .and_then(|node| node.attribute("Name"))
        .ok_or_else(bad)?;
    let id = child(system, "EventID")
        .and_then(|node| node.text()?.parse().ok())
        .ok_or_else(bad)?;
    let utc = child(system, "TimeCreated")
        .and_then(|node| node.attribute("SystemTime"))
        .ok_or_else(bad)?;
    let utc = crate::collectors::browser_etw::filetime(utc).map_err(|_| bad())?;
    Ok((source, id, utc))
}

fn application(event: Node<'_, '_>, source: &str, id: u32) -> io::Result<Option<Value>> {
    if (source == "Application Error" && id == 1000) || source == "Application Hang" {
        let data = child(event, "EventData").ok_or_else(|| invalid("missing DWM fault event data"))?;
        let fields = data
            .children()
            .filter(|node| node.has_tag_name("Data"))
            .collect::<Vec<_>>();
        let field = |name, index| {
            fields
                .iter()
                .find(|node| node.attribute("Name") == Some(name))
                .or_else(|| fields.get(index))
                .and_then(Node::text)
                .unwrap_or_default()
        };
        let app = field("AppName", 0);
        if app.is_empty() {
            return Err(invalid("missing application fault image"));
        }
        let value = if source == "Application Error" {
            json!({"kind":"crash", "app":app, "module":field("ModuleName", 3),
                   "code":field("ExceptionCode", 6), "offset":field("FaultingOffset", 7)})
        } else {
            let kind = fields
                .iter()
                .filter_map(Node::text)
                .rev()
                .find(|value| {
                    ["Quiesce", "Cross", "Unknown", "Top"]
                        .iter()
                        .any(|part| value.contains(part))
                })
                .unwrap_or_default();
            json!({"kind":"hang", "app":app, "type":kind})
        };
        return Ok(Some(value));
    }
    if matches!(source, "Dwminit" | "Desktop Window Manager") {
        let level = child(event, "System")
            .and_then(|node| child(node, "Level"))
            .and_then(|node| node.text())
            .ok_or_else(|| invalid("missing DWM event level"))?;
        let message = child(event, "RenderingInfo")
            .and_then(|node| child(node, "Message"))
            .and_then(|node| node.text())
            .unwrap_or_default();
        let lower = message.to_ascii_lowercase();
        if matches!(level, "1" | "2" | "3") || ["exited", "fail", "error"].iter().any(|term| lower.contains(term)) {
            return Ok(Some(
                json!({"kind":"dwm-event", "app":"dwm.exe", "source":source, "id":id,
                "message":message.lines().next().unwrap_or_default().trim()}),
            ));
        }
    }
    Ok(None)
}

/// Parse bounded wevtutil RenderedXml output and retain only faults inside the sampling bracket.
pub fn event_samples(application_xml: &str, system_xml: &str, bracket: RangeInclusive<u64>) -> io::Result<Faults> {
    let mut faults = (Vec::new(), Vec::new());
    for (xml, app_channel) in [(application_xml, true), (system_xml, false)] {
        if xml.trim().is_empty() {
            continue;
        }
        let document = Document::parse(xml).map_err(io::Error::other)?;
        let root = document.root_element();
        if !root.has_tag_name("Events") {
            return Err(invalid("missing DWM event query root"));
        }
        for event in root.children().filter(Node::is_element) {
            if !event.has_tag_name("Event") {
                return Err(invalid("invalid DWM event element"));
            }
            let (source, id, utc) = source(event)?;
            if !bracket.contains(&utc) {
                continue;
            }
            if app_channel {
                if let Some(value) = application(event, source, id)? {
                    faults.0.push(Timed { utc, value });
                }
            } else if matches!(
                (source, id),
                ("Display", 4101) | ("Microsoft-Windows-WER-SystemErrorReporting", 1001)
            ) {
                faults.1.push(Timed {
                    utc,
                    value: SystemEvent {
                        source: source.into(),
                        id,
                    },
                });
            }
        }
    }
    Ok(faults)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::collectors::browser_etw::filetime;

    fn event(provider: &str, id: u32, at: &str, data: &str) -> String {
        format!(
            r#"<Event xmlns="http://schemas.microsoft.com/win/2004/08/events/event"><System><Provider Name="{provider}"/><EventID>{id}</EventID><Level>2</Level><TimeCreated SystemTime="{at}"/></System>{data}</Event>"#
        )
    }

    #[test]
    fn parses_only_boot_scoped_faults_and_keeps_application_identity() {
        let boot = "2026-12-05T05:00:00.0000001Z";
        let end = "2026-12-05T05:10:00.0000000Z";
        let data =
            "<EventData><Data Name='AppName'>dwm.exe</Data><Data Name='ExceptionCode'>889800b3</Data></EventData>";
        let application = format!(
            "<Events>{}{}</Events>",
            event("Application Error", 1000, boot, data),
            event("Application Hang", 1002, "2026-12-05T04:59:59Z", data)
        );
        let system = format!(
            "<Events>{}{}</Events>",
            event("Display", 4101, end, ""),
            event("Display", 4101, "2026-12-05T05:10:00.0000001Z", "")
        );
        let (app, system) =
            event_samples(&application, &system, filetime(boot).unwrap()..=filetime(end).unwrap()).unwrap();
        assert_eq!(app.len(), 1);
        assert_eq!(app[0].value["app"], "dwm.exe");
        assert_eq!(app[0].value["code"], "889800b3");
        assert_eq!(system.len(), 1);
        assert_eq!(system[0].value.id, 4101);
    }
}
