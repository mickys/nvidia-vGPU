use rounds_core::manifests::load_plan_inputs;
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

#[test]
fn srgb_border_trial_6308_fixture_matches_recorded_capture() {
    use sha2::{Digest, Sha256};

    // The checked-in capture normalizes the #154 receipt's line endings
    // and exit-record trailing space. Trial 6308 has no region summaries
    // or harness verdict. Leave registration to #500's interactive run.
    let capture = include_bytes!("../../../tests/fixtures/pt24/srgb-border-native.txt");
    assert_eq!(
        format!("{:x}", Sha256::digest(capture)),
        "6fe031d99c2a8811956408e296763e98babc10bf13e11955f3a9044fca67e7df",
        "trial 6308 capture changed"
    );
}
