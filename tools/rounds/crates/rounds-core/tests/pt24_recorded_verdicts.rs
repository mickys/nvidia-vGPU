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

const LARGE_FRAMEBUFFER: &str = "vulkan-large-framebuffer-installed";

const OTHER_DISPOSITIONS: &[&str] = &[
    "d3d11-create-655",
    "d3d9-suite-650b",
    "vk-clear-653",
    "vk-tri-653",
    // Awaiting native cube and Sunshine compiler qualification on card 625.
    "cube-sampling-625",
    "sunshine-compiler-625",
    "sunshine-convert-660",
    // Pending native qualification on card #625.
    "d3d11-fl11-trial",
    "d3d11-fl11-u7",
    "d3d11-suite-640-a",
    "d3d11-suite-640-a10",
    "d3d11-suite-640-b",
    "vidproc-643",
    "vk-present-632",
    // Pending native qualification on card #625.
    "gl-suite-a",
    "gl-suite-b",
    "swapchain-661-11",
    "swapchain-661-12",
    // Pending native qualification on card #625.
    "audio-check-622",
    "d12-pack-copy",
    "d12-pack-features",
    "d12-pack-queue",
    "d3d10-array",
    "d3d10-coverage",
    "d3d10-cube",
    "d3d10-geometry",
    "d3d10-indexed-instanced",
    "d3d10-instanced",
    "d3d10-level101",
    "d3d10-msaa",
    "d3d10-queries",
    "d3d10-stream-output",
    "d3d11-0-dispatch-indirect",
    "d3d11-0-stream",
    "d3d11-1-negotiation",
    "d3d11-compute-square",
    "d3d11-cs-bindings",
    "d3d11-ffmpeg-device",
    "d3d11-msaa-capture-tiled",
    "d3d11-shared-nt-bgra",
    "d3d11-shared-nt-fp16",
    "d3d11-stream-output-shader",
    "d3d12-dispatch",
    "d3d12-formats",
    "d3d12-imgui-seq-633",
    "d3d12-multistream",
    "d3d12-present",
    "d3d12-textured-quad",
    "d3d12-textured-quad-100",
    "d3d9-imgui-startup",
    "d3d9-shader-frame-anisotropy",
    "d3d9-shader-frame-arithmetic",
    "d3d9-shader-frame-blend",
    "d3d9-shader-frame-constants",
    "d3d9-shader-frame-cube",
    "d3d9-shader-frame-cubemips",
    "d3d9-shader-frame-declaration",
    "d3d9-shader-frame-depth",
    "d3d9-shader-frame-fill",
    "d3d9-shader-frame-fixedlight",
    "d3d9-shader-frame-flow",
    "d3d9-shader-frame-locks",
    "d3d9-shader-frame-mipmap",
    "d3d9-shader-frame-mrt",
    "d3d9-shader-frame-mrtdepth",
    "d3d9-shader-frame-mrtquery",
    "d3d9-shader-frame-multisampler",
    "d3d9-shader-frame-pixel",
    "d3d9-shader-frame-query",
    "d3d9-shader-frame-raster",
    "d3d9-shader-frame-sampler",
    "d3d9-shader-frame-stretch",
    "d3d9-shader-frame-subroutine",
    "d3d9-shader-frame-target",
    "d3d9-shader-frame-upload",
    "d3d9-shader-frame-userdraw",
    "d3d9-shader-frame-vertex",
    "d9-pack-alpha",
    "d9-pack-caps",
    "d9-pack-clear",
    "d9-pack-depth",
    "d9-pack-indexed",
    "d9-pack-rtt",
    "d9-pack-shader",
    "d9-pack-texture",
    "d9-pack-triangle",
    "d9-pack-upload",
    "dwm-fl11-631",
    "dxgi-swapchain-d3d10",
    "dxgi-swapchain-d3d11",
    "gl-core-array-shader",
    "gl-core-compat-list",
    "gl-core-depth",
    "gl-core-extensions",
    "gl-core-framebuffer",
    "gl-core-indices",
    "gl-core-instanced",
    "gl-core-lit-cube",
    "gl-core-mrt",
    "gl-core-texture",
    "gl-core-timer-blit",
    "gl-core-ubo",
    "gl-core-uniforms",
    "gl-icd-634",
    "gl-pack-arrays",
    "gl-pack-blend",
    "gl-pack-depth",
    "gl-pack-lighting",
    "gl-pack-lists",
    "gl-pack-matrix",
    "gl-pack-pixels",
    "gl-pack-stencil",
    "gl-pack-texture",
    "gl-pack-triangle",
    "mode-switch",
    "modes-list",
    // Pending native qualification on card #615.
    "d3d10-device",
    "d3d11-alpha-modes",
    "d3d11-constant-updates",
    "d3d11-cube-faces",
    "d3d11-depth-functions",
    "d3d11-generated-mips",
    "d3d11-index-widths",
    "d3d11-instance-stream",
    "d3d11-msaa-capture-region",
    "d3d11-msaa-capture-shared",
    "d3d11-msaa-capture-whole",
    "d3d11-stencil-ops",
    "d3d11-typed-targets",
    "d3d11-viewport-rtt",
    "d3d12-barrier",
    "d3d12-pipeline",
    "d3d12-root",
    "d3d9-draw-indexed-primitive",
    "d3d9-set-indices",
    "d3d9-set-indices-um",
    "dxgi-dup",
    "gl-core-context",
    "gl-core-shader",
    "gl-core-triangle",
    "wgc-capture",
    // Judged by pt24_large_framebuffer_judges_trial_14026_summary below.
    LARGE_FRAMEBUFFER,
    // Judged by fullscreen_present_manifest_judges_recorded_windows.
    "d3d11-present-srgb-fullscreen",
    // Pending native qualification on card #500.
    "d3d12-device",
    "d3d12-device-harness-warp",
    "d3d9-surface-ops",
    "reference-files",
    // Pending native qualification on card #594.
    "nvumd-record",
    // Pending native computation and readback qualification on card #607.
    "cuda-compute",
    // Mapping-only native capture is pending on card #607.
    "cuda-mapping",
    // JSONL replays use the retained desktop baseline captures below.
    "desktop-baseline-load",
    "desktop-baseline-watch",
    "system-sampler",
    // The run dispatcher tests the Reason 14 trace bracket and evidence custody.
    "reason14-console",
    // Runner image traces awaiting native captures on card #578.
    "d3d9-api-trace",
    "d3d11-api-trace",
    "d3d12-api-trace",
    // Diagnostic probe awaiting its first native capture on card #586.
    "edge-gpu-ddi-trace",
    // Pending native qualification on card #600.
    "wddm-compute-bind",
    // New same-boot diagnostics awaiting native captures on card #547.
    "wddm-same-boot-disable-enable",
    "wddm-same-boot-restart",
    "wddm-same-boot-restart-adopt",
    // Pending native qualification on card #595.
    "nvumd-escapes",
    // Pending native qualification on card #596.
    "nvumd-alloc",
    // Diagnostic probe for card #586: prints the Edge GPU process DDI trace, judges only that it finished.
    "edge-gpu-trace",
    // Edge GPU-process start repro awaiting its first native capture on card #586.
    "d3d11-dcomp-device",
    // Nonlocal budget probe awaiting its first isolated native run on card #610.
    "vidmem-budget-636",
    // nvumd-discover user-mode probes awaiting their first native run on card #594.
    "d3d-umd-691",
    "d3d-umd-691-d3d9ex",
    "gl-probe-690",
    "vk_icd_692",
    // Graphics stack step 7 manifests awaiting their first native runs on cards #594/#625.
    "d3d11-compute-matrix",
    "d3d11-typed-sample-formats",
    "d3d12-compute-678",
    "d3d12-flip-300",
    "d3d12-resources-679",
    "dda-capture-675",
    "desktop-cursor",
    "display_modes_677",
    "gl-dx-interop-687",
    "gl-suite-context",
    "gl-window-676",
    "hdr_mode_686",
    "sunshine-chain-680",
    "sunshine-chain-680-dup1",
    "sunshine-shaders-681",
    "vk-caps-685",
    "vk-cube",
    "vk-interop",
    // Graphics stack step 9 GL manifests awaiting their first native runs on card #625.
    "gl-suite-app",
    "gl-suite-gl4",
];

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
    for manifest in manifests.iter().filter(|manifest| manifest.qualification.is_none()) {
        assert!(
            OTHER_DISPOSITIONS.contains(&manifest.name.as_str())
                || RECORDINGS.iter().any(|recording| recording.manifest == manifest.name),
            "{}: missing PT-24 recording or explicit disposition",
            manifest.name
        );
    }

    for recording in RECORDINGS {
        let manifest = manifests
            .iter()
            .find(|manifest| manifest.name == recording.manifest)
            .unwrap_or_else(|| panic!("{}: missing manifest for PT-24 recording", recording.manifest));
        let stdout = replay_stdout(&fixtures, recording.stdout, recording.result);
        let reference_stdout = recording
            .reference
            .map(|file| replay_stdout(&fixtures, file, recording.result));
        let reference = reference_stdout.as_ref().map(|stdout| Capture {
            stdout: stdout.as_bytes(),
            stderr: b"",
            exit_code: Some(0),
        });
        let verdict = verdict::judge(manifest, stdout.as_bytes(), Some(0), reference.as_ref());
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
fn pt24_large_framebuffer_judges_trial_14026_summary() {
    let rounds = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let manifest = load_plan_inputs(&rounds.join("../../windrivers2"))
        .unwrap()
        .into_iter()
        .find(|manifest| manifest.name == LARGE_FRAMEBUFFER)
        .expect("missing large framebuffer manifest");
    let receipts = include_str!("../../../tests/fixtures/pt24/vulkan-raster-receipts.md");
    let summary = "RESULT PASS: 6 groups, 51 checks";

    for mode in ["installed", "direct-installed"] {
        let heading = format!("## Large framebuffer ({mode})\n");
        let (_, receipt) = receipts.split_once(&heading).unwrap();
        let (_, block) = receipt.split_once("```text\n").unwrap();
        let (block, _) = block.split_once("```").unwrap();
        let stdout = block.strip_suffix("RUNNER_EXIT=0\n").unwrap();
        assert_eq!(stdout.lines().last(), Some(summary));
        // Retain the native output and translate the recorded process exit to
        // the terminal line emitted by the current harness.
        let stdout = format!("{stdout}EXIT 0\n");
        let verdict = verdict::judge(&manifest, stdout.as_bytes(), Some(0), None);
        assert_eq!(verdict.status, Status::Pass, "{mode}: {verdict:?}");

        for count in [53, 55] {
            let mutant = stdout.replace(summary, &format!("RESULT PASS: 6 groups, {count} checks"));
            let verdict = verdict::judge(&manifest, mutant.as_bytes(), Some(0), None);
            assert_eq!(verdict.status, Status::Fail, "{mode}, {count}: {verdict:?}");
            assert!(verdict.exit_line_ok);
            assert_eq!(verdict.unmatched_patterns, manifest.judged);
        }
        assert_eq!(manifest.judged, [format!("^{summary}$")]);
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

#[test]
fn desktop_acquisition_manifests_accept_recorded_jsonl() {
    let rounds = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let fixtures = rounds.join("tests/fixtures/collectors/desktop_baseline/boot1");
    let manifests = load_plan_inputs(&rounds.join("../../windrivers2")).unwrap();
    for (name, fixture) in [
        ("desktop-baseline-load", "load.jsonl"),
        ("desktop-baseline-watch", "boot-desktop.jsonl"),
        ("system-sampler", "boot-system.jsonl"),
    ] {
        let manifest = manifests.iter().find(|manifest| manifest.name == name).unwrap();
        let stdout = fs::read(fixtures.join(fixture)).unwrap();
        assert_eq!(
            verdict::judge(manifest, &stdout, Some(0), None).status,
            Status::Pass,
            "{name}"
        );
        assert_eq!(
            verdict::judge(manifest, &stdout, Some(1), None).status,
            Status::Fail,
            "{name}"
        );
        assert_eq!(
            verdict::judge(manifest, b"", Some(0), None).status,
            Status::Fail,
            "{name}"
        );
    }
}
