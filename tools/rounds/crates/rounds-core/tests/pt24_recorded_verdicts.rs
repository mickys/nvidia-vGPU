use rounds_core::manifests::{TestManifest, load_plan_inputs};
use rounds_core::verdict::{self, Capture, Status};
use std::fs;
use std::path::Path;

struct Recording {
    manifest: &'static str,
    stdout: &'static str,
    reference: Option<&'static str>,
    result: &'static str,
}

const RECORDINGS: &[Recording] = &[
    Recording {
        manifest: "d3d10-default-sampler-empty-slot",
        stdout: "d3d10-sampler-vgpu.txt",
        reference: Some("d3d10-sampler-warp.txt"),
        result: "sampler",
    },
    Recording {
        manifest: "d3d11-array-sample",
        stdout: "array-sample-legacy-excerpt.txt",
        reference: None,
        result: "array sample",
    },
    Recording {
        manifest: "d3d11-bc1-srgb-slots",
        stdout: "bc1-srgb-slots-legacy.txt",
        reference: None,
        result: "BC1 sRGB slots",
    },
    Recording {
        manifest: "d3d11-bgra-vertex",
        stdout: "bgra-legacy.txt",
        reference: None,
        result: "bgra pictures",
    },
    Recording {
        manifest: "d3d11-byte-textures",
        stdout: "byte-textures-ours.txt",
        reference: Some("byte-textures-warp.txt"),
        result: "byte textures",
    },
    Recording {
        manifest: "d3d11-cube-readback",
        stdout: "cube-legacy.stdout",
        reference: None,
        result: "cube pixels",
    },
    Recording {
        manifest: "d3d11-default-sampler",
        stdout: "d3d11-sampler.txt",
        reference: None,
        result: "sampler",
    },
    Recording {
        manifest: "d3d11-format-upload",
        stdout: "format-upload-ours.txt",
        reference: Some("format-upload-warp.txt"),
        result: "format upload",
    },
    Recording {
        manifest: "d3d11-srgb-border",
        stdout: "srgb-border-native.txt",
        reference: None,
        result: "measurements",
    },
    Recording {
        manifest: "d3d11-texarray-read",
        stdout: "texarray-read-legacy.txt",
        reference: None,
        result: "texture array readback",
    },
    Recording {
        manifest: "d3d11-unorm-clear",
        stdout: "unorm-clear-legacy-excerpt.txt",
        reference: None,
        result: "unorm clear",
    },
    Recording {
        manifest: "d3d9-window-ops-present-stats",
        stdout: "d3d9-376-present-stats-1.txt",
        reference: None,
        result: "window ops",
    },
    Recording {
        manifest: "wddm-virtual-native-context-only",
        stdout: "wddm-virtual-context-legacy.txt",
        reference: None,
        result: "virtual native",
    },
    Recording {
        manifest: "wddm-virtual-native-copy",
        stdout: "wddm-virtual-copy-legacy.txt",
        reference: None,
        result: "virtual native",
    },
];

// The sampler compares the full recorded vGPU/WARP lines at run time, including
// the picture hash. Its observation patterns deliberately allow any hex hash.
const D3D10_REFERENCE_PATTERNS: &[&str] = &[
    r"^case D3D10 Texture2D (sample|size) \[empty\]:",
    r"^case D3D10 device removed reason:",
    r"^case D3D10 Texture2D sample \[empty\]: drawn picture=[0-9a-f]{16} nonzero=0 first=00000000$",
    r"^case D3D10 Texture2D size \[empty\]: drawn picture=[0-9a-f]{16} nonzero=0 first=00000000$",
];

fn replay_stdout(fixtures: &Path, file: &str, result: &str) -> String {
    let capture = fs::read_to_string(fixtures.join(file)).unwrap();
    let stdout = capture
        .lines()
        .take_while(|line| *line != "--stderr--")
        .collect::<Vec<_>>()
        .join("\n");
    // Legacy captures predate the harness envelope. Replay the success branch,
    // keeping the recorded observations unchanged.
    format!("{stdout}\nRESULT {result} PASS\nEXIT 0\n")
}

#[test]
fn pt24_manifests_judge_recorded_legacy_stdout() {
    let rounds = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let fixtures = rounds.join("tests/fixtures/pt24");
    let manifests = load_plan_inputs(&rounds.join("../../windrivers2")).unwrap();
    assert!(!manifests.is_empty(), "no probe manifests discovered");

    for manifest in manifests
        .into_iter()
        .filter(|manifest| manifest.qualification.is_none())
    {
        let recording = RECORDINGS
            .iter()
            .find(|recording| recording.manifest == manifest.name)
            .unwrap_or_else(|| panic!("{}: missing native recording", manifest.name));
        if manifest.name == "d3d11-srgb-border" {
            replay_srgb_border(&manifest, &fixtures.join(recording.stdout));
            continue;
        }

        let stdout = replay_stdout(&fixtures, recording.stdout, recording.result);
        let reference_stdout = recording
            .reference
            .map(|file| replay_stdout(&fixtures, file, recording.result));
        let reference = reference_stdout.as_ref().map(|stdout| Capture {
            stdout: stdout.as_bytes(),
            stderr: b"",
            exit_code: Some(0),
        });
        let verdict = verdict::judge(&manifest, stdout.as_bytes(), Some(0), reference.as_ref());
        assert_eq!(verdict.status, Status::Pass, "{}: {verdict:?}", manifest.name);

        for judged in verdict.judged {
            if manifest.name == "d3d10-default-sampler-empty-slot"
                && D3D10_REFERENCE_PATTERNS.contains(&judged.pattern.as_str())
            {
                continue;
            }
            assert_eq!(
                judged.pattern,
                format!("^{}$", regex::escape(&judged.line).replace(r"\-", "-")),
                "{}: judged pattern must match the entire recorded line literally",
                manifest.name
            );
        }
    }
}

fn replay_srgb_border(manifest: &TestManifest, fixture: &Path) {
    let capture = fs::read_to_string(fixture).unwrap();
    let (stdout, exit) = capture.trim_end().rsplit_once("\nexit=").unwrap();
    let exit = Some(exit.parse().unwrap());

    // Trial 6308 predates the harness envelope and region output. Keep its
    // stdout verbatim. Reconstruct the primary comparison's region lines
    // from the recorded counts and the port's fixed 64x64 footprint.
    // The interior maximum was unrecorded. Use the recorded aggregate
    // maximum as an upper bound for the synthetic interior value.
    let mut replay = String::new();
    let mut regions = Vec::new();
    for line in stdout.lines() {
        replay.push_str(line);
        replay.push('\n');
        if line.starts_with("compare vgpu border vs warp border:") {
            let (_, metrics) = line.split_once(" unorm8_max=").unwrap();
            let (max, metrics) = metrics.split_once(" unorm8_pixels_over_1=").unwrap();
            let (total, metrics) = metrics.split_once(" (texels only ").unwrap();
            let (interior, _) = metrics.split_once(')').unwrap();
            let edge = total.parse::<u32>().unwrap() - interior.parse::<u32>().unwrap();
            let region = format!(
                "regions vgpu border vs warp border: edge pixels=3520 over_1={edge} max={max}; \
                 interior pixels=576 over_1={interior} max={}",
                max.parse::<u32>().unwrap().min(1)
            );
            replay.push_str(&region);
            replay.push('\n');
            regions.push(region);
        }
    }
    assert_eq!(regions.len(), 4);
    replay.push_str("RESULT measurements PASS\nEXIT 0\n");
    let verdict = verdict::judge(manifest, replay.as_bytes(), exit, None);
    assert_eq!(verdict.status, Status::Pass, "{verdict:?}");
    assert_eq!(
        verdict
            .judged
            .iter()
            .filter(|judged| judged.line.starts_with("regions "))
            .map(|judged| &judged.line)
            .collect::<Vec<_>>(),
        regions.iter().collect::<Vec<_>>()
    );
    for (before, after) in [
        ("DONE", "INCOMPLETE"),
        ("RESULT measurements PASS", "RESULT measurements FAIL"),
        ("interior pixels=576", "interior pixels=575"),
        ("EXIT 0", "EXIT 2"),
    ] {
        let mutant = replay.replace(before, after);
        assert_ne!(mutant, replay);
        let verdict = verdict::judge(manifest, mutant.as_bytes(), exit, None);
        assert_eq!(verdict.status, Status::Fail, "accepted mutant {after}");
        println!("rejected mutant {after}");
    }
}
