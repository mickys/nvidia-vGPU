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

#[derive(Default)]
pub struct FlipEvents {
    pub bugchecks: u32,
    pub kernel_power: Vec<String>,
    pub application: Vec<String>,
    pub dwm_exits: u32,
    pub display_timeouts: u32,
}

pub fn flip_events(application_xml: &str, system_xml: &str, bracket: RangeInclusive<u64>) -> io::Result<FlipEvents> {
    let mut faults = FlipEvents::default();
    for (xml, application_channel) in [(application_xml, true), (system_xml, false)] {
        if xml.trim().is_empty() {
            continue;
        }
        let document = Document::parse(xml).map_err(io::Error::other)?;
        let root = document.root_element();
        if !root.has_tag_name("Events") {
            return Err(invalid("missing flip event query root"));
        }
        for event in root.children().filter(Node::is_element) {
            let (provider, id, utc) = source(event)?;
            if !bracket.contains(&utc) {
                continue;
            }
            if application_channel {
                if provider.eq_ignore_ascii_case("Dwminit") {
                    faults.dwm_exits += 1;
                }
                if let Some(value) = application(event, provider, id)? {
                    let field = |key| value[key].as_str().unwrap_or_default();
                    match field("kind") {
                        "crash" => faults.application.push(format!(
                            "crash {} {} {}",
                            field("app"),
                            field("code"),
                            field("module")
                        )),
                        "hang" => faults.application.push(format!("hang {}", field("app"))),
                        _ => {}
                    }
                }
            } else {
                match id {
                    41 => {
                        let code = child(event, "EventData")
                            .and_then(|data| {
                                data.children()
                                    .find(|node| node.attribute("Name") == Some("BugcheckCode"))
                            })
                            .and_then(|node| node.text())
                            .unwrap_or_default();
                        faults.kernel_power.push(format!("BugcheckCode={code}"));
                    }
                    1001 if provider.contains("BugCheck") || provider.contains("WER-SystemErrorReporting") => {
                        faults.bugchecks += 1
                    }
                    4101 => faults.display_timeouts += 1,
                    _ => {}
                }
            }
        }
    }
    Ok(faults)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::collectors::browser_etw::filetime;

    const APPLICATION: &str = include_str!("../../../../../../tests/fixtures/guest/dwm-provider-application.xml");
    const SYSTEM: &str = include_str!("../../../../../../tests/fixtures/guest/dwm-provider-system.xml");
    const BOOT: &str = "2026-12-05T05:00:00.0000001Z";
    const END: &str = "2026-12-05T05:10:00.0000000Z";

    fn window() -> RangeInclusive<u64> {
        filetime(BOOT).unwrap()..=filetime(END).unwrap()
    }

    #[test]
    fn parses_legacy_fault_shapes() {
        let (app, system) = event_samples(APPLICATION, SYSTEM, window()).unwrap();
        assert_eq!(app.len(), 1);
        assert_eq!(
            app[0].value,
            json!({"app":"dwm.exe","kind":"crash","module":"dwmcore.dll",
            "code":"889800b3","offset":"0000000000001000"})
        );
        assert_eq!(system.len(), 1);
        assert_eq!(system[0].value.id, 4101);
    }

    #[test]
    fn flip_events_retain_only_events_inside_boot_window() {
        let faults = flip_events(APPLICATION, SYSTEM, window()).unwrap();
        assert_eq!(faults.application, ["crash dwm.exe 889800b3 dwmcore.dll"]);
        assert_eq!(faults.display_timeouts, 1);

        let before_boot = APPLICATION.replace(BOOT, "2026-12-05T05:00:00.0000000Z");
        let after_end = SYSTEM.replace(END, "2026-12-05T05:10:00.0000001Z");
        let faults = flip_events(&before_boot, &after_end, window()).unwrap();
        assert!(faults.application.is_empty());
        assert_eq!(faults.display_timeouts, 0);
    }

    #[test]
    fn event_rejects_unexpected_empty_root() {
        assert!(event_samples("<Unexpected/>", "<Events/>", window()).is_err());
        assert!(event_samples("<Events/>", "<Unexpected/>", window()).is_err());
        let (application, system) = event_samples("<Events/>", "<Events/>", window()).unwrap();
        assert!(application.is_empty() && system.is_empty());
    }

    #[test]
    fn event_requires_system_fields() {
        for field in [
            "<Provider Name=\"Display\"/>",
            "<EventID>4101</EventID>",
            "<TimeCreated SystemTime=\"2026-12-05T05:10:00.0000000Z\"/>",
        ] {
            assert!(event_samples("", &SYSTEM.replace(field, ""), window()).is_err());
        }
    }

    #[test]
    fn event_filters_system_provider_and_id() {
        let system = event_samples("", &SYSTEM.replace("Name=\"Display\"", "Name=\"Unrelated\""), window())
            .unwrap()
            .1;
        assert!(system.is_empty());
        let system = event_samples("", &SYSTEM.replace("4101", "4102"), window()).unwrap().1;
        assert!(system.is_empty());
        let wer = SYSTEM
            .replace("Display", "Microsoft-Windows-WER-SystemErrorReporting")
            .replace("4101", "1001");
        assert_eq!(event_samples("", &wer, window()).unwrap().1.len(), 1);
    }

    #[test]
    fn event_filters_system_time_window() {
        for utc in ["2026-12-05T05:00:00.0000000Z", "2026-12-05T05:10:00.0000001Z"] {
            assert!(
                event_samples("", &SYSTEM.replace(END, utc), window())
                    .unwrap()
                    .1
                    .is_empty()
            );
        }
    }

    #[test]
    fn event_filters_application_time_window() {
        let application = APPLICATION.replace(BOOT, "2026-12-05T04:59:59Z");
        assert!(event_samples(&application, "", window()).unwrap().0.is_empty());
    }
}
