//! Code Integrity Operational bookmarks shared by the runner and strict replay.

use super::browser_module_identity::{child, child_text, tick};
use serde::{Deserialize, Serialize};
use std::time::{Duration, SystemTime};

pub const CHANNEL: &str = "Microsoft-Windows-CodeIntegrity/Operational";
pub const WAIT: Duration = Duration::from_secs(30);

#[derive(Clone, Debug, Deserialize, Eq, PartialEq, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Bookmark {
    pub boot_id: String,
    pub record: u64,
    pub utc: String,
}

impl Bookmark {
    pub fn from_xml(boot_id: String, xml: &str) -> Option<Self> {
        let document = roxmltree::Document::parse(xml).ok()?;
        let root = document.root_element();
        let event = if root.has_tag_name("Events") {
            root.first_element_child()?
        } else {
            root
        };
        let system = child(event, "System")?;
        if child_text(system, "Channel")? != CHANNEL {
            return None;
        }
        let bookmark = Self {
            boot_id,
            record: child_text(system, "EventRecordID")?.parse().ok()?,
            utc: child(system, "TimeCreated")?.attribute("SystemTime")?.into(),
        };
        bookmark.valid().then_some(bookmark)
    }

    pub fn valid(&self) -> bool {
        !self.boot_id.is_empty() && self.record > 0 && tick(&self.utc).is_ok()
    }

    pub fn covers(&self, before: &Self, capture_end_utc: &str) -> bool {
        self.valid()
            && self.boot_id == before.boot_id
            && self.record > before.record
            && tick(&self.utc)
                .ok()
                .zip(tick(capture_end_utc).ok())
                .is_some_and(|(record, end)| record >= end)
    }

    pub fn emitted_by(&self, now: SystemTime) -> bool {
        let epoch = tick("1970-01-01T00:00:00Z").expect("Unix epoch");
        tick(&self.utc)
            .ok()
            .zip(now.duration_since(SystemTime::UNIX_EPOCH).ok())
            .is_some_and(|(record, now)| i128::from(record - epoch) <= (now.as_nanos() / 100) as i128)
    }
}

/// Format an observed guest clock at Windows FILETIME precision.
pub fn guest_utc(time: SystemTime) -> String {
    let fraction = time
        .duration_since(SystemTime::UNIX_EPOCH)
        .unwrap_or_default()
        .subsec_nanos()
        / 100;
    let seconds = crate::utc::utc_at(time);
    format!("{}.{fraction:07}Z", seconds.trim_end_matches('Z'))
}

pub fn filetime_utc(ticks: u64) -> Option<String> {
    let unix = ticks.checked_sub(116_444_736_000_000_000)?;
    let timestamp =
        SystemTime::UNIX_EPOCH.checked_add(Duration::new(unix / 10_000_000, (unix % 10_000_000) as u32 * 100))?;
    Some(guest_utc(timestamp))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_only_code_integrity_operational_bookmarks() {
        let xml = format!(
            r#"<Events><Event xmlns="http://schemas.microsoft.com/win/2004/08/events/event"><System><TimeCreated SystemTime="2026-11-19T19:44:25.1234567Z"/><EventRecordID>101</EventRecordID><Channel>{CHANNEL}</Channel></System></Event></Events>"#
        );
        let bookmark = Bookmark::from_xml("boot".into(), &xml).unwrap();
        assert_eq!(bookmark.record, 101);
        assert_eq!(bookmark.utc, "2026-11-19T19:44:25.1234567Z");
        assert!(Bookmark::from_xml("boot".into(), &xml.replace(CHANNEL, "System")).is_none());
    }
}
