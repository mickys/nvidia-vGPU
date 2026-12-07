use super::*;

struct Window<'a>(&'a mut Fake);

#[derive(Default)]
struct Fake {
    events: Vec<String>,
    pixels: Vec<[u8; 3]>,
    frame: usize,
    missing_at: Option<usize>,
    short_frame: bool,
    detached: bool,
    rebind_on_topology: bool,
    rebound: bool,
    no_displays: bool,
    topology_error: bool,
    mode_result: i32,
    mode_no_effect: bool,
    lose_observation: bool,
    restore_error: bool,
    resolution: Option<Resolution>,
}

impl PaintConsole for Fake {
    type Window<'a> = Window<'a>;

    fn open_window(
        &mut self,
        display: &str,
        width: usize,
        height: usize,
        background: [u8; 3],
    ) -> io::Result<Window<'_>> {
        assert_eq!((width, height, background), (640, 480, [24, 40, 56]));
        assert_eq!(display, r"\\.\DISPLAY2");
        assert!(!self.detached);
        self.events.push("open".into());
        self.frame = 0;
        self.pixels = vec![background; width * height];
        Ok(Window(self))
    }
}

impl PaintWindow for Window<'_> {
    fn paint(&mut self, damage: Square) -> io::Result<()> {
        let step = self.0.frame - 1;
        assert_eq!(damage.x, [8, 88, 168, 248, 328, 408, 488, 568][step % 8]);
        assert_eq!(damage.y, [6, 66, 126, 186, 246, 306, 366, 426][step / 8]);
        assert_eq!((damage.width, damage.height), (64, 48));
        // Legacy RGB values at steps 0 and 63, independent of the paint request.
        match step {
            0 => assert_eq!(damage.rgb, [40, 220, 0]),
            63 => assert_eq!(damage.rgb, [229, 31, 27]),
            _ => {}
        }
        for y in damage.y..damage.y + damage.height {
            self.0.pixels[y * 640 + damage.x..y * 640 + damage.x + damage.width].fill(damage.rgb);
        }
        Ok(())
    }

    fn compose(&mut self, settle: Duration) -> io::Result<()> {
        let expected = match self.0.frame {
            0 => 1500,
            1..=64 => 150,
            65..=84 => 37,
            _ => panic!("unexpected composition"),
        };
        assert_eq!(settle.as_millis(), expected);
        Ok(())
    }

    fn capture(&mut self) -> io::Result<Vec<[u8; 3]>> {
        let mut pixels = self.0.pixels.clone();
        if self.0.missing_at == Some(self.0.frame) {
            for y in 6..54 {
                pixels[y * 640 + 8..y * 640 + 72].fill([24, 40, 56]);
            }
        }
        if self.0.short_frame {
            pixels.pop();
        }
        self.0.frame += 1;
        Ok(pixels)
    }

    fn close(self) -> io::Result<()> {
        self.0.events.push("close".into());
        Ok(())
    }
}

impl DisplayConsole for Fake {
    type Configuration = ();
    type SavedMode = Option<Resolution>;

    fn save_configuration(&mut self) -> io::Result<()> {
        self.events.push("save topology".into());
        Ok(())
    }

    fn restore_configuration(&mut self, _: ()) -> io::Result<()> {
        self.events.push("restore topology".into());
        if self.restore_error {
            return Err(io::Error::other("restore failed"));
        }
        self.detached = false;
        self.rebound = false;
        self.resolution = None;
        Ok(())
    }

    fn observe(&mut self) -> io::Result<Desktop> {
        self.events.push("observe".into());
        if self.lose_observation && self.resolution.is_some() {
            return Err(io::Error::other("observation lost"));
        }
        let mut attached = vec![Display {
            name: "primary".into(),
            is_vgpu: false,
            primary: true,
            current: Mode {
                resolution: self.resolution.unwrap_or(Resolution(800, 600)),
                hz: 60,
            },
            offered: vec![],
        }];
        if self.no_displays {
            attached.clear();
        } else if !self.detached {
            attached.push(Display {
                name: TEST_DISPLAY.into(),
                is_vgpu: !self.rebound,
                primary: false,
                current: Mode {
                    resolution: Resolution(1024, 768),
                    hz: 60,
                },
                offered: vec![],
            });
        }
        Ok(Desktop {
            attached,
            dwm_pids: vec![42],
        })
    }

    fn set_topology(&mut self, topology: Topology) -> io::Result<i32> {
        self.events.push(format!("{topology:?}"));
        self.detached = topology == Topology::External;
        self.rebound = self.rebind_on_topology;
        Ok(if self.topology_error { 31 } else { 0 })
    }

    fn settle(&mut self, duration: Duration) -> io::Result<()> {
        self.events.push(format!("settle {}", duration.as_secs()));
        Ok(())
    }

    fn save_mode(&mut self, device: &str) -> io::Result<Self::SavedMode> {
        assert_eq!(device, "primary");
        self.events.push("save mode".into());
        Ok(self.resolution)
    }

    fn change_mode(&mut self, device: &str, size: Resolution, test: bool) -> io::Result<i32> {
        assert_eq!((device, size), ("primary", Resolution(1024, 768)));
        self.events.push(if test { "test mode" } else { "apply mode" }.into());
        if !test && self.mode_result == 0 && !self.mode_no_effect {
            self.resolution = Some(size);
        }
        Ok(self.mode_result)
    }

    fn restore_mode(&mut self, device: &str, saved: Self::SavedMode) -> io::Result<()> {
        assert_eq!(device, "primary");
        self.events.push("restore mode".into());
        self.resolution = saved;
        Ok(())
    }
}

#[test]
fn legacy_capture_count_and_cadence() {
    let note = include_str!("../../../../tests/fixtures/pt36-desktop-updates-legacy-note.txt");
    assert!(note.contains("matched 85 of 85 captures"));
    let mut fake = Fake::default();
    let result = desktop_updates(&mut fake, TEST_DISPLAY).unwrap();
    assert_eq!(result.differences, vec![0; 85]);
    assert_eq!(result.status(), Status::Pass);
    assert_eq!(fake.events, ["open", "close"]);
}

#[test]
fn missing_older_square_in_incremental_or_idle_frame_fails() {
    for frame in [2, 84] {
        let mut fake = Fake {
            missing_at: Some(frame),
            ..Fake::default()
        };
        let result = desktop_updates(&mut fake, TEST_DISPLAY).unwrap();
        assert_eq!(result.differences[frame], 3072);
        assert_eq!(result.status(), Status::Fail);
    }
}

#[test]
fn incomplete_capture_cannot_pass_and_window_closes() {
    let mut fake = Fake {
        short_frame: true,
        ..Fake::default()
    };
    assert_eq!(
        desktop_updates(&mut fake, TEST_DISPLAY).unwrap_err().kind(),
        io::ErrorKind::InvalidData
    );
    assert_eq!(fake.events, ["open", "close"]);
}

#[test]
fn topology_order_attachment_gating_and_mode_restore() {
    let mut fake = Fake::default();
    let result = display_changes(
        &mut fake,
        TEST_DISPLAY,
        false,
        &[Topology::External, Topology::Extend],
        &DEFAULT_RESOLUTIONS[..1],
    )
    .unwrap();
    assert_eq!(result.status(), Status::Pass);
    assert!(result.topologies[0].updates.is_none());
    assert_eq!(result.topologies[1].updates.as_ref().unwrap().status(), Status::Pass);
    assert_eq!(result.modes.len(), 1);
    assert_eq!(result.modes[0].device, "primary");
    assert!(result.modes[0].updates.is_some());
    assert_eq!(
        fake.events,
        [
            "observe",
            "save topology",
            "External",
            "settle 8",
            "observe",
            "Extend",
            "settle 8",
            "observe",
            "open",
            "close",
            "observe",
            "save mode",
            "test mode",
            "apply mode",
            "settle 5",
            "observe",
            "open",
            "close",
            "restore mode",
            "settle 5",
            "restore topology",
        ]
    );
}

#[test]
fn exercises_remaining_display_after_external_detaches_selected_output() {
    let mut fake = Fake::default();
    let result = display_changes(
        &mut fake,
        TEST_DISPLAY,
        false,
        &[Topology::External],
        &DEFAULT_RESOLUTIONS[..1],
    )
    .unwrap();
    let [remaining] = result.before_modes.attached.as_slice() else {
        panic!("expected one remaining display");
    };
    assert_eq!(remaining.name, "primary");
    assert_ne!(remaining.current.resolution, DEFAULT_RESOLUTIONS[0]);
    assert_eq!(result.modes.len(), 1);
    let mode = &result.modes[0];
    assert_eq!(mode.device, remaining.name);
    assert_eq!(mode.requested, DEFAULT_RESOLUTIONS[0]);
    assert_eq!((mode.tested, mode.applied), (0, 0));
    assert!(mode.updates.is_none());
    assert_eq!(result.status(), Status::Pass);
}

#[test]
fn rechecks_adapter_binding_for_composition_unless_display_is_explicit() {
    for explicit in [false, true] {
        let mut fake = Fake {
            rebind_on_topology: true,
            ..Fake::default()
        };
        let result = display_changes(
            &mut fake,
            TEST_DISPLAY,
            explicit,
            &[Topology::Extend],
            &DEFAULT_RESOLUTIONS[..1],
        )
        .unwrap();
        assert_eq!(result.topologies[0].updates.is_some(), explicit);
        assert_eq!(result.modes[0].updates.is_some(), explicit);
    }
}

#[test]
fn failed_topology_does_not_run_updates() {
    let note = include_str!("../../../../tests/fixtures/pt36-display-changes-legacy-note.txt");
    assert!(note.contains("clone topology step returns 31"));
    let mut fake = Fake {
        topology_error: true,
        ..Fake::default()
    };
    let result = display_changes(&mut fake, TEST_DISPLAY, false, &[Topology::Clone], &[]).unwrap();
    assert_eq!(result.status(), Status::Fail);
    assert_eq!(result.topologies[0].result, 31);
    assert!(!fake.events.iter().any(|event| event == "open"));
    assert_eq!(fake.events.last().unwrap(), "restore topology");
}

#[test]
fn failed_mode_switch_is_observed_but_not_painted() {
    let note = include_str!("../../../../tests/fixtures/pt36-display-changes-legacy-note.txt");
    assert!(note.contains("refused (-2)"));
    let mut fake = Fake {
        mode_result: -2,
        ..Fake::default()
    };
    let result = display_changes(&mut fake, TEST_DISPLAY, false, &[], &DEFAULT_RESOLUTIONS[..1]).unwrap();
    assert_eq!(result.status(), Status::Pass);
    let mode = &result.modes[0];
    assert_eq!((mode.tested, mode.applied), (-2, -2));
    assert!(mode.updates.is_none());
    assert_eq!(
        fake.events,
        [
            "observe",
            "save topology",
            "observe",
            "save mode",
            "test mode",
            "apply mode",
            "settle 5",
            "observe",
            "restore topology",
        ]
    );
}

#[test]
fn acknowledged_but_unobserved_mode_is_not_painted_and_is_restored() {
    let mut fake = Fake {
        mode_no_effect: true,
        ..Fake::default()
    };
    let result = display_changes(&mut fake, TEST_DISPLAY, false, &[], &DEFAULT_RESOLUTIONS[..1]).unwrap();
    assert_eq!(result.status(), Status::Pass);
    assert!(result.modes[0].updates.is_none());
    assert!(
        fake.events
            .ends_with(&["restore mode".into(), "settle 5".into(), "restore topology".into()])
    );
}

#[test]
fn restores_mode_and_topology_on_lost_observation() {
    let mut fake = Fake {
        lose_observation: true,
        ..Fake::default()
    };
    assert_eq!(
        display_changes(&mut fake, TEST_DISPLAY, false, &[], &DEFAULT_RESOLUTIONS[..1])
            .unwrap_err()
            .to_string(),
        "observation lost"
    );
    assert!(
        fake.events
            .ends_with(&["restore mode".into(), "settle 5".into(), "restore topology".into()])
    );
    assert_eq!(fake.resolution, None);
}

#[test]
fn restoration_error_prevents_pass() {
    let mut fake = Fake {
        restore_error: true,
        ..Fake::default()
    };
    assert_eq!(
        display_changes(&mut fake, TEST_DISPLAY, false, &[], &[])
            .unwrap_err()
            .to_string(),
        "restore failed"
    );
}

#[test]
fn no_attached_display_refuses_before_changing_topology() {
    let mut fake = Fake {
        no_displays: true,
        ..Fake::default()
    };
    assert_eq!(
        display_changes(
            &mut fake,
            TEST_DISPLAY,
            false,
            &DEFAULT_TOPOLOGIES,
            &DEFAULT_RESOLUTIONS
        )
        .unwrap_err()
        .kind(),
        io::ErrorKind::NotFound
    );
    assert_eq!(fake.events, ["observe"]);
}

#[test]
fn corruption_after_applied_mode_fails_the_plan_and_restores() {
    let mut fake = Fake {
        missing_at: Some(84),
        ..Fake::default()
    };
    let result = display_changes(&mut fake, TEST_DISPLAY, false, &[], &DEFAULT_RESOLUTIONS[..1]).unwrap();
    assert_eq!(result.status(), Status::Fail);
    assert_eq!(result.modes[0].updates.as_ref().unwrap().differences[84], 3072);
    assert_eq!(fake.resolution, None);
}

#[test]
fn restores_mode_and_topology_when_capture_is_incomplete() {
    let mut fake = Fake {
        short_frame: true,
        ..Fake::default()
    };
    let error = display_changes(&mut fake, TEST_DISPLAY, false, &[], &DEFAULT_RESOLUTIONS[..1]).unwrap_err();
    assert_eq!(error.kind(), io::ErrorKind::InvalidData);
    assert!(fake.events.ends_with(&[
        "close".into(),
        "restore mode".into(),
        "settle 5".into(),
        "restore topology".into()
    ]));
}

#[test]
fn only_the_bound_adapter_luid_can_select_a_display() {
    use serde_json::json;
    let mut observed = json!({"adapters": [
        {"instance_id": "other", "luid": "00000000:00000001", "luid_error": null},
        {"instance_id": "PCI", "luid": "fffffffe:00001234", "luid_error": null}
    ]});
    assert_eq!(adapter_luid(&observed, "pci"), Some(0xfffffffe00001234));
    assert_eq!(adapter_luid(&observed, "absent"), None);
    observed["adapters"][1]["luid_error"] = json!("failed");
    assert_eq!(adapter_luid(&observed, "pci"), None);
    observed["adapters"][1]["luid_error"] = json!(null);
    let entry = observed["adapters"][1].clone();
    observed["adapters"].as_array_mut().unwrap().push(entry);
    assert_eq!(adapter_luid(&observed, "pci"), None);
}

#[test]
fn retained_desktop_cli_verdicts_match_the_port() {
    let updates = include_str!("../../../../tests/fixtures/pt36-desktop-updates-legacy.stdout");
    let report = desktop_updates(&mut Fake::default(), TEST_DISPLAY).unwrap();
    let total = report.differences.len();
    let mismatched = report.differences.iter().filter(|count| **count != 0).count();
    let worst = report.differences.iter().max().unwrap();
    assert!(
        updates.lines().any(|line| line
            == format!("Display={TEST_DISPLAY} Captures={total} Mismatched={mismatched} WorstPixels={worst}"))
    );
    assert!(updates.lines().any(|line| line == "PASS"));
    assert_eq!(report.status(), Status::Pass);

    let changes = include_str!("../../../../tests/fixtures/pt36-display-changes-legacy.stdout");
    let legacy_topologies: Vec<_> = changes
        .lines()
        .filter_map(|line| {
            let (_, tail) = line.strip_prefix("step ")?.split_once(' ')?;
            let (name, tail) = tail.split_once(" SetDisplayConfig=")?;
            Some((name, tail.split_once(' ')?.0.parse::<i32>().unwrap()))
        })
        .collect();
    let mut fake = Fake::default();
    let mut topology_results = Vec::new();
    for (&topology, (name, result)) in DEFAULT_TOPOLOGIES.iter().zip(&legacy_topologies) {
        assert_eq!(format!("{topology:?}").to_lowercase(), *name);
        fake.topology_error = *result != 0;
        let observed = display_changes(&mut fake, TEST_DISPLAY, false, &[topology], &[]).unwrap();
        topology_results.push(observed.topologies.into_iter().next().unwrap());
    }
    assert_eq!(legacy_topologies.len(), DEFAULT_TOPOLOGIES.len());
    assert_eq!(
        topology_results.iter().map(|step| step.result).collect::<Vec<_>>(),
        legacy_topologies.iter().map(|(_, code)| *code).collect::<Vec<_>>()
    );
    assert!(topology_results[3].updates.is_none());
    assert!(
        changes
            .lines()
            .any(|line| line.trim() == "vGPU output not attached: nothing to check")
    );
}

const TEST_DISPLAY: &str = r"\\.\DISPLAY2";

const DISPLAY1: &str = r"\\.\DISPLAY1";

#[test]
fn selects_only_the_attached_bound_adapter_display() {
    let attached = [(DISPLAY1.into(), false), (TEST_DISPLAY.into(), true)];
    let sources = [DISPLAY1.to_ascii_lowercase()];
    assert_eq!(select_display(None, &attached[..1], &sources).unwrap(), DISPLAY1);
    assert_eq!(select_display(None, &attached, &sources).unwrap(), DISPLAY1);
}

#[test]
fn reports_no_qualifying_display_with_the_full_attached_set() {
    assert!(select_display(None, &[], &[]).unwrap_err().attached.is_empty());
    let attached = [(TEST_DISPLAY.into(), true)];
    let refusal = select_display(None, &attached, &[DISPLAY1.into()]).unwrap_err();
    assert_eq!(refusal.attached, [TEST_DISPLAY]);
}

#[test]
fn refuses_two_qualifying_displays_even_with_a_primary() {
    let attached = [(DISPLAY1.into(), true), (TEST_DISPLAY.into(), false)];
    let refusal = select_display(None, &attached, &[DISPLAY1.into(), TEST_DISPLAY.into()]).unwrap_err();
    assert_eq!(refusal.attached, [DISPLAY1, TEST_DISPLAY]);
}

#[test]
fn explicit_display_takes_precedence_over_adapter_selection() {
    let attached = [(DISPLAY1.into(), false), (TEST_DISPLAY.into(), true)];
    assert_eq!(
        select_display(Some(TEST_DISPLAY), &attached, &[DISPLAY1.into()]).unwrap(),
        TEST_DISPLAY
    );
}
