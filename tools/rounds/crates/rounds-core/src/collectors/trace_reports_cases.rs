use super::*;

macro_rules! fixture {
    ($name:literal) => {
        include_str!(concat!("../../../../tests/fixtures/collectors/trace_reports/", $name))
    };
}

#[test]
fn blits_filter_dwm_and_keep_every_subrectangle() {
    let events: Vec<Event> = serde_json::from_str(fixture!("events.json")).unwrap();
    let report = dwm_blits(&events, &BTreeSet::from([7]));
    assert_eq!(
        report.lines,
        [
            "166 submit=1 redirected=0 flags=0 src=0,0,800,600 dst=10,20,810,620 subrects=2",
            "167 final=1 count=2 left=0 100 top=0 20 right=60 140 bottom=40 60",
        ]
    );
    assert_eq!(
        report.tally,
        report.lines.into_iter().map(|line| (line, 1)).collect::<Vec<_>>()
    );
}

#[test]
fn reason14_uses_trace_process_names_and_preserves_absent_adapter() {
    let events: Vec<Event> = serde_json::from_str(fixture!("events.json")).unwrap();
    let names = BTreeMap::from([(42, "reused PID".into())]);
    let report = reason14_report(&events, &names);
    assert_eq!(report.errors, BTreeMap::from([(("14", "WindowsTerminal.exe"), 1)]));
    assert_eq!(report.events, 7);
    assert_eq!(report.adapters, [&events[3]]);
    assert_eq!(report.last_error, Some(&events[2]));
    assert_eq!(
        report.terminal_devices,
        [TerminalDevice {
            pid: 42,
            id: 27,
            opcode: 1,
            device: Some("0xff"),
            adapter: None,
            client_type: Some("4"),
        }]
    );
}

#[test]
fn present_timing_preserves_integer_ticks_and_groups_by_destination_request() {
    let names = BTreeMap::from([(7, "dwm".into())]);
    let reports = umd_present_callbacks(
        fixture!("present.txt").lines().map(|line| (7, line)),
        &names,
        10_000_000,
    )
    .unwrap();
    let csv = fixture!("present.txt")
        .lines()
        .map(|payload| format!("one,two,three,four,five,six,seven,eight,nine,00000007,\"{payload}\"\n"))
        .collect::<String>();
    assert_eq!(umd_present_csv(&csv, &names, 10_000_000).unwrap(), reports);
    assert_eq!(reports.len(), 2);
    assert!(!reports[0].group.requested);
    assert_eq!(reports[0].median_us, 300.0);
    assert!(reports[1].group.requested);
    assert_eq!(reports[1].process, "dwm");
    assert_eq!(reports[1].count, 2);
    assert_eq!(reports[1].median_us, 100.0);
    assert_eq!(reports[1].p95_us, 100.0);
}

#[test]
fn upload_includes_exactly_one_millisecond_in_waits() {
    let report = upload_and_map_summary(fixture!("upload.txt").lines());
    let csv = fixture!("upload.txt")
        .lines()
        .map(|payload| format!("provider,\"{payload}\",extra\n"))
        .collect::<String>();
    assert_eq!(upload_csv(&csv), report);
    let timing = &report.groups[&UploadGroup::Process {
        exe: "dwm.exe",
        op: "copy",
        dst_gpu: true,
    }];
    assert_eq!(report.events, 3);
    assert_eq!(
        *timing,
        UploadTiming {
            count: 3,
            total_us: 3999,
            median_us: 1000,
            p95_us: 1000,
            max_us: 2000,
            waits: 2,
            wait_us: 3000,
        }
    );
    assert_eq!(
        report.groups[&UploadGroup::Failure {
            op: "copy",
            status: 0x80004005,
            exe: "dwm.exe"
        }]
            .count,
        1
    );
}
