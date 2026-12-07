use rounds_core::manifests::{Reference, Session, TestManifest, check_manifests, load_plan_inputs};
use rounds_core::profile::Profiles;
use rounds_core::verdict::{Status, judge};
use std::collections::BTreeSet;
use std::fs;
use std::path::{Path, PathBuf};

const REAL_MANIFEST: &str = include_str!("../../../../../windrivers2/tests/d3d11-bgra-vertex.test.toml");

fn windrivers() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../../windrivers2")
}

#[test]
fn rejects_invalid_fields() {
    let profiles = Profiles::load(&windrivers()).unwrap();
    let path = Path::new("d3d11-bgra-vertex.test.toml");
    let cases = [
        ("schema = 1", "schema = 2", "schema"),
        ("name = \"d3d11-bgra-vertex\"", "name = \"Other\"", "name"),
        ("test_d3d11_bgra_vertex.exe", "../probe.exe", "program"),
        ("profile = \"default\"", "profile = \"absent\"", "unknown profile"),
        ("session = \"system\"", "session = \"service\"", "session"),
        ("reference = \"none\"", "reference = \"wine\"", "reference"),
        (
            "precondition = \"driver-code0\"",
            "precondition = \"booted\"",
            "precondition",
        ),
        ("args = []\nexpected", "args = [1]\nexpected", "args"),
        ("args = []\nexpected", "args = [\"\\u0000\"]\nexpected", "NUL"),
        ("expected_exit = 0", "expected_exit = -1", "expected_exit"),
        ("timeout_s = 600", "", "timeout_s"),
        ("timeout_s = 600", "timeout_s = 0", "timeout_s"),
        ("timeout_s = 600", "timeout_s = 3601", "timeout_s"),
        ("^PASS: pictures=6 of 6 failures=0$", "[", "invalid judged pattern"),
        (
            "reference_args = []",
            "reference_args = [\"--warp\"]",
            "require a reference",
        ),
        ("cards = [363]", "cards = [0]", "cards"),
        ("cold = false", "cold = 1", "cold"),
        ("steps = []", "steps = [\"soak:0\"]", "step"),
        ("collectors = []", "collectors = [\"../test\"]", "collectors"),
        ("collectors = []", "collectors = []\nunknown = 1", "unknown field"),
    ];
    for (from, to, expected) in cases {
        assert!(REAL_MANIFEST.contains(from));
        let broken = REAL_MANIFEST.replace(from, to);
        let error = TestManifest::parse(path, &broken, &profiles).unwrap_err();
        assert!(error.to_string().contains(expected), "{to:?}: {error}");
    }

    let legacy = REAL_MANIFEST.replace("legacy_exit_line = false", "legacy_exit_line = true");
    for pattern in ["^EXIT ", "^EXIT 0$", "^EXIT"] {
        let broken = legacy.replace("^PASS: pictures=6 of 6 failures=0$", pattern);
        let error = TestManifest::parse(path, &broken, &profiles).unwrap_err();
        assert!(error.to_string().contains("legacy_exit_line"), "{pattern}: {error}");
    }

    let warp = REAL_MANIFEST.replace("reference = \"none\"", "reference = \"warp\"");
    let nul = warp.replace("reference_args = []", r#"reference_args = ["\u0000"]"#);
    let error = TestManifest::parse(path, &nul, &profiles).unwrap_err();
    assert!(error.to_string().contains("NUL"));
    let broken = warp.replace("compare = []", "compare = [\"^MISSING\"]");
    let error = TestManifest::parse(path, &broken, &profiles).unwrap_err();
    assert!(error.to_string().contains("subset"));
    for (kind, expected) in [("warp", Reference::Warp), ("basic-render", Reference::BasicRender)] {
        let text = REAL_MANIFEST
            .replace("reference = \"none\"", &format!("reference = {kind:?}"))
            .replace("session = \"system\"", "session = \"interactive\"");
        let manifest = TestManifest::parse(path, &text, &profiles).unwrap();
        assert_eq!(manifest.reference, expected);
        assert_eq!(manifest.session, Session::Interactive);
    }
}

#[test]
fn support_files_default_to_empty_and_require_plain_distinct_names() {
    let profiles = Profiles::load(&windrivers()).unwrap();
    let path = Path::new("d3d11-bgra-vertex.test.toml");
    assert!(
        TestManifest::parse(path, REAL_MANIFEST, &profiles)
            .unwrap()
            .support_files
            .is_empty()
    );
    for entries in [
        r#"["../shader.spv"]"#,
        r#"["dir/shader.spv"]"#,
        r#"['dir\shader.spv']"#,
        r#"["C:shader.spv"]"#,
        r#"["."]"#,
        r#"["shader.spv", "SHADER.spv"]"#,
        r#"["test_d3d11_bgra_vertex.exe"]"#,
    ] {
        let text = format!("{REAL_MANIFEST}\nsupport_files = {entries}");
        let error = TestManifest::parse(path, &text, &profiles).unwrap_err();
        assert!(error.to_string().contains("support_files"), "{error}");
    }
}

#[test]
fn repository_plan_inputs_are_valid_and_ordered() {
    let root = windrivers();
    let inputs = load_plan_inputs(&root).unwrap();
    assert!(!inputs.is_empty());
    assert!(inputs.windows(2).all(|pair| pair[0].name < pair[1].name));
    for input in &inputs {
        println!("{input:?}");
    }
    let build = Path::new("gate-build");
    let mut goals = Vec::new();
    check_manifests(&root, build, |test, goal| {
        assert!(test.make_targets(build).any(|target| target == goal));
        goals.push(goal.to_path_buf());
        Ok::<(), &str>(())
    })
    .unwrap();
    assert_eq!(
        goals.len(),
        inputs
            .iter()
            .map(|test| usize::from(test.program.is_some()) + test.support_files.len())
            .sum::<usize>()
    );
    for name in [
        "vertex.spv",
        "uniform.spv",
        "uniform-range-fragment.spv",
        "uniform-tail-fragment.spv",
    ] {
        assert!(goals.contains(&build.join("vulkan-raster-replay").join(name)));
    }
    let failure = check_manifests(&root, build, |_, _| Err("no rule to make target")).unwrap_err();
    assert!(failure.to_string().contains("no rule to make target"));
}

#[test]
fn fullscreen_present_manifest_judges_recorded_windows() {
    let root = windrivers();
    let path = root.join("tests/d3d11-present-srgb-fullscreen.test.toml");
    let profiles = Profiles::load(&root).unwrap();
    let manifest = TestManifest::parse(&path, &fs::read_to_string(&path).unwrap(), &profiles).unwrap();
    assert!(manifest.cold, "a second exclusive run in the same boot was refused");

    let captures = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tests/fixtures/collectors/present_ratio");
    for (window, expected) in [(1, Status::Pass), (2, Status::Fail)] {
        let stdout = fs::read(captures.join(format!("out{window}.txt"))).unwrap();
        let exit = fs::read_to_string(captures.join(format!("exit{window}.txt"))).unwrap();
        let verdict = judge(&manifest, &stdout, Some(exit.trim().parse().unwrap()), None);
        assert_eq!(verdict.status, expected, "window {window}: {verdict:?}");
    }
}

#[test]
fn validates_verifier_and_trace_steps() {
    let profiles = Profiles::load(&windrivers()).unwrap();
    let path = Path::new("d3d11-bgra-vertex.test.toml");
    let with_step = |step: &str| REAL_MANIFEST.replace("steps = []", &format!("steps = [{step:?}]"));
    for step in ["verifier:0x1a", "verifier:FF", "trace:profile-1"] {
        TestManifest::parse(path, &with_step(step), &profiles).unwrap();
    }
    for step in ["verifier:", "verifier:0x", "verifier:xyz", "trace:", "trace:../profile"] {
        let error = TestManifest::parse(path, &with_step(step), &profiles).unwrap_err();
        assert!(error.to_string().contains("invalid step"), "{error}");
    }
}

fn fixture(case: &str) -> PathBuf {
    let root = std::env::temp_dir().join(format!("rounds-manifest-{case}-{}", std::process::id()));
    let tests = root.join("tests");
    fs::create_dir_all(&tests).unwrap();
    fs::write(
        root.join("profiles.toml"),
        "schema = 1\n[profile.default]\ndescription = \"Test fixture\"\nrisk = \"user-mode\"\nswitches = {}\n[profile.other]\ndescription = \"Other profile\"\nrisk = \"user-mode\"\nswitches = {}\n",
    )
    .unwrap();
    fs::create_dir(root.join("mk")).unwrap();
    fs::write(root.join("Makefile"), "").unwrap();

    root
}

#[test]
fn orders_modes_by_name_and_rejects_duplicate_invocations() {
    let root = fixture("modes");
    let tests = root.join("tests");
    let primary = REAL_MANIFEST.replace("name = \"d3d11-bgra-vertex\"", "name = \"x\"");
    let secondary = primary.replace("name = \"x\"", "name = \"x-2\"");
    fs::write(tests.join("x.test.toml"), &primary).unwrap();
    let second_path = tests.join("x-2.test.toml");
    fs::write(
        &second_path,
        secondary.replace("\nargs = []", "\nargs = [\"--second\"]"),
    )
    .unwrap();

    let inputs = load_plan_inputs(&root).unwrap();
    assert_eq!(
        inputs.iter().map(|test| test.name.as_str()).collect::<Vec<_>>(),
        ["x", "x-2"]
    );
    assert_eq!(inputs[0].program, inputs[1].program);

    fs::write(
        &second_path,
        secondary.replace("steps = []", r#"steps = ["verifier:0x1"]"#),
    )
    .unwrap();
    let inputs = load_plan_inputs(&root).unwrap();
    assert_eq!(inputs[0].args, inputs[1].args);
    assert_ne!(inputs[0].steps, inputs[1].steps);

    fs::write(&second_path, &secondary).unwrap();
    let duplicate = load_plan_inputs(&root).unwrap_err();
    assert!(duplicate.to_string().contains("duplicate invocation: x and x-2"));
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn accepts_subdirectory_program_and_rejects_bad_components() {
    let profiles = Profiles::load(&windrivers()).unwrap();
    let path = Path::new("d3d11-bgra-vertex.test.toml");
    let parse = |program: &str| {
        let text = REAL_MANIFEST.replace(r#""test_d3d11_bgra_vertex.exe""#, &format!("{program:?}"));
        TestManifest::parse(path, &text, &profiles)
    };
    for program in ["wow64/osvgpu-wow64-probe.exe", "_dir.1+/prog_v2.exe"] {
        let manifest = parse(program).unwrap();
        assert_eq!(
            manifest.make_target(Path::new("../../build")).unwrap(),
            Path::new("../../build").join(program)
        );
    }
    assert!(parse(&format!("{}.exe", "a".repeat(196))).is_ok());
    for program in [
        "/probe.exe",
        "dir//probe.exe",
        "dir/../probe.exe",
        "./probe.exe",
        r"dir\probe.exe",
        ".dir/probe.exe",
        "-dir/probe.exe",
        "dir/probe.EXE",
        &format!("{}.exe", "a".repeat(197)),
    ] {
        assert!(parse(program).unwrap_err().to_string().contains("bad program path"));
    }
}

#[test]
fn manifest_risk_can_raise_but_cannot_lower_profile_risk() {
    let profiles = Profiles::load(&windrivers()).unwrap();
    let path = Path::new("d3d11-bgra-vertex.test.toml");
    let above = REAL_MANIFEST.replace("risk = \"user-mode\"", "risk = \"restart\"");
    TestManifest::parse(path, &above, &profiles).unwrap();
    let below = REAL_MANIFEST.replace("risk = \"user-mode\"", "risk = \"test-only\"");
    let error = TestManifest::parse(path, &below, &profiles).unwrap_err();
    assert!(error.to_string().contains("risk below profile: d3d11-bgra-vertex"));
}

#[test]
fn refuses_restart_after_prerequisite_run() {
    let profiles = Profiles::load(&windrivers()).unwrap();
    let path = Path::new("d3d11-bgra-vertex.test.toml");
    let with_steps = |steps| REAL_MANIFEST.replace("steps = []", steps);
    TestManifest::parse(path, &with_steps(r#"steps = ["restart", "run:setup"]"#), &profiles).unwrap();
    let bad = with_steps(r#"steps = ["run:setup", "soak:1", "restart"]"#);
    let error = TestManifest::parse(path, &bad, &profiles).unwrap_err();
    assert!(error.to_string().contains("run step before restart: d3d11-bgra-vertex"));
}

#[test]
fn prerequisite_must_exist_match_profile_and_session_and_not_chain() {
    let root = fixture("prerequisites");
    let tests = root.join("tests");
    let write = |name: &str, text: &str| {
        fs::write(
            tests.join(format!("{name}.test.toml")),
            text.replace("name = \"d3d11-bgra-vertex\"", &format!("name = {name:?}")),
        )
        .unwrap();
    };
    let with_run = |name: &str| REAL_MANIFEST.replace("steps = []", &format!("steps = [\"run:{name}\"]"));
    write("a-test", &with_run("a-test"));
    assert!(
        load_plan_inputs(&root)
            .unwrap_err()
            .to_string()
            .contains("self-referencing run prerequisite")
    );
    write("a-test", &with_run("z-setup"));
    assert!(
        load_plan_inputs(&root)
            .unwrap_err()
            .to_string()
            .contains("missing run prerequisite")
    );
    for (setup, message) in [
        (
            REAL_MANIFEST.replace("profile = \"default\"", "profile = \"other\""),
            "different profile",
        ),
        (
            REAL_MANIFEST.replace("session = \"system\"", "session = \"interactive\""),
            "different session",
        ),
        (with_run("a-test"), "chained run prerequisite"),
    ] {
        write("z-setup", &setup);
        let error = load_plan_inputs(&root).unwrap_err();
        assert!(error.to_string().contains(message), "{error}");
    }
    write("z-setup", REAL_MANIFEST);
    assert_eq!(load_plan_inputs(&root).unwrap().len(), 2);
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn uses_rust_regex_syntax() {
    let profiles = Profiles::load(&windrivers()).unwrap();
    let path = Path::new("d3d11-bgra-vertex.test.toml");
    let with_pattern =
        |pattern: &str| REAL_MANIFEST.replace(r#""^PASS: pictures=6 of 6 failures=0$""#, &format!("'{pattern}'"));
    TestManifest::parse(path, &with_pattern(r"(?i)^pass: \p{Greek}+$"), &profiles).unwrap();
    for pattern in [r"(PASS)\1", r"PASS(?=!)"] {
        assert!(
            TestManifest::parse(path, &with_pattern(pattern), &profiles)
                .unwrap_err()
                .to_string()
                .contains("invalid judged pattern")
        );
    }
}

#[test]
fn validator_and_judge_share_the_byte_regex_dialect() {
    let profiles = Profiles::load(&windrivers()).unwrap();
    let path = Path::new("d3d11-bgra-vertex.test.toml");
    let stdout = b"\xff\nRESULT bgra pictures PASS\nEXIT 0\n";

    // A compact Unicode repetition exceeds the builder's default compiled size limit.
    for (pattern, expected) in [(r"(?-u:\xFF)", Status::Pass), (r"\w{100000}", Status::Infra)] {
        let input = REAL_MANIFEST.replace(r#""^PASS: pictures=6 of 6 failures=0$""#, &format!("'{pattern}'"));
        let parsed = TestManifest::parse(path, &input, &profiles);
        assert_eq!(parsed.is_ok(), expected == Status::Pass, "{pattern}: {parsed:?}");
        let manifest = parsed.unwrap_or_else(|error| {
            assert!(error.to_string().contains("invalid judged pattern"), "{error}");
            // Bypass validation to exercise the judge's rejection path.
            let mut manifest = TestManifest::parse(path, REAL_MANIFEST, &profiles).unwrap();
            manifest.judged[0] = pattern.into();
            manifest
        });
        assert_eq!(judge(&manifest, stdout, Some(0), None).status, expected, "{pattern}");
    }
}

const MAKE_TARGETS: &str = include_str!("test-manifest-make-targets.txt");
const SOURCE_ONLY: &str = include_str!("test-manifest-source-only.txt");

fn inventory_rows() -> impl Iterator<Item = (&'static str, &'static str, &'static str)> {
    include_str!("test-manifest-inventory.txt")
        .lines()
        .filter(|line| !line.is_empty() && !line.starts_with('#'))
        .map(|line| {
            let (item, entry) = line.split_once('\t').expect("item and disposition");
            let (disposition, reason) = entry.split_once("; ").expect("disposition and reason");
            assert!(!reason.is_empty(), "missing reason: {item}");
            (item, disposition, reason)
        })
}

#[test]
fn every_recorded_windows_test_recipe_is_accounted_for() {
    let programs: BTreeSet<_> = MAKE_TARGETS.lines().collect();
    let sources: BTreeSet<_> = SOURCE_ONLY.lines().collect();
    let mut covered_sources = BTreeSet::new();
    let manifests = load_plan_inputs(&windrivers()).unwrap();
    let mut covered: BTreeSet<_> = manifests.iter().filter_map(|test| test.program.as_deref()).collect();
    for (program, disposition, _) in inventory_rows() {
        if program.starts_with("tests/") {
            assert!(matches!(disposition, "host" | "source-only"));
            assert!(windrivers().join(program).is_file(), "missing source: {program}");
            assert!(covered_sources.insert(program), "repeated inventory source: {program}");
        } else {
            assert!(matches!(disposition, "offline" | "tool" | "unresolved"));
            assert!(covered.insert(program), "repeated inventory program: {program}");
        }
    }
    assert_eq!(programs, covered);
    assert_eq!(sources, covered_sources);
}

#[cfg(target_os = "linux")]
mod live_inventory {
    use super::*;
    use std::collections::BTreeMap;
    use std::process::{Command, Output, Stdio};
    use std::time::{Duration, Instant};

    #[derive(Default)]
    struct Rule<'a> {
        prerequisites: Vec<&'a str>,
        recipe: Vec<&'a str>,
    }

    fn make_rules(database: &str) -> BTreeMap<&str, Rule<'_>> {
        let (_, files) = database.split_once("\n# Files\n").expect("make Files section");
        let (files, _) = files
            .split_once("\n# files hash-table stats:")
            .expect("complete make Files section");
        let mut rules = BTreeMap::<_, Rule<'_>>::new();
        let mut current = None;
        for line in files.lines() {
            if let Some(command) = line.strip_prefix('\t') {
                if let Some(rule) = current {
                    rules.get_mut(rule).unwrap().recipe.push(command);
                }
            } else if line.is_empty() {
                current = None;
            } else if !line.starts_with('#')
                && let Some((goal, prerequisites)) = line.split_once(':')
            {
                let rule = rules.entry(goal).or_default();
                rule.prerequisites.extend(prerequisites.split_whitespace());
                current = Some(goal);
            }
        }
        rules
    }

    fn c_source(path: &str) -> bool {
        path.ends_with(".c") || path.ends_with(".cpp")
    }

    fn has_entry_point(source: &str) -> bool {
        // Match a definition, including a multiline signature, and skip prototypes.
        source.match_indices('(').any(|(index, _)| {
            let before = source[..index].trim_end();
            let name = before
                .rsplit(|ch: char| !ch.is_ascii_alphanumeric() && ch != '_')
                .next()
                .unwrap();
            matches!(name, "main" | "wmain" | "WinMain" | "wWinMain")
                && source[index + 1..]
                    .split_once(')')
                    .is_some_and(|(_, after)| after.trim_start().starts_with('{'))
        })
    }

    fn source_only(root: &Path, directory: &Path, prerequisites: &BTreeSet<&str>, sources: &mut BTreeSet<String>) {
        for entry in fs::read_dir(directory).unwrap() {
            let entry = entry.unwrap();
            let path = entry.path();
            let kind = entry.file_type().unwrap();
            let relative = path.strip_prefix(root).unwrap().to_str().unwrap();
            if kind.is_dir() {
                source_only(root, &path, prerequisites, sources);
            } else if kind.is_file()
                && c_source(relative)
                && !prerequisites.contains(relative)
                && has_entry_point(&fs::read_to_string(&path).unwrap())
            {
                sources.insert(relative.to_owned());
            }
        }
    }

    fn check_snapshot(label: &str, recorded: &str, live: BTreeSet<&str>) {
        let recorded: BTreeSet<_> = recorded.lines().collect();
        let added: Vec<_> = live.difference(&recorded).collect();
        let removed: Vec<_> = recorded.difference(&live).collect();
        assert!(
            added.is_empty() && removed.is_empty(),
            "{label} snapshot drift: added {added:?}, removed {removed:?}"
        );
    }

    fn recipe_runs(goal: &str, rule: &Rule<'_>, program: &str, build: &str, sweep: &str) -> bool {
        let file = format!("{build}/{program}");
        let build_operand = format!("$(BUILD)/{program}");
        if goal == "umd-sweep" {
            return rule.prerequisites.contains(&file.as_str())
                && rule
                    .recipe
                    .iter()
                    .any(|line| line.starts_with("\"$(BUILD)/c_run_umd_sweep\" "))
                && rule
                    .recipe
                    .iter()
                    .any(|line| line.trim_end().ends_with(" $(WINDOWS_TEST_RUNNER)"))
                && program.strip_suffix(".exe").is_some_and(|stem| {
                    sweep.lines().any(|line| {
                        line.trim_start()
                            .strip_prefix("X(")
                            .and_then(|entry| entry.split_once(')'))
                            .is_some_and(|(entry, _)| entry == stem)
                    })
                });
        }
        rule.recipe.iter().any(|command| {
            command.contains("$(WINDOWS_TEST_RUNNER)")
                && (command.contains(&build_operand)
                    || (rule.prerequisites.first() == Some(&file.as_str())
                        && (command.contains("$<") || command.contains("$(<F)"))))
        })
    }

    fn make_output(command: &mut Command, scratch: &Path) -> std::io::Result<Output> {
        fs::create_dir_all(scratch)?;
        let stdout = scratch.join("stdout");
        let stderr = scratch.join("stderr");
        let mut child = command
            .stdout(Stdio::from(fs::File::create(&stdout)?))
            .stderr(Stdio::from(fs::File::create(&stderr)?))
            .spawn()?;
        let deadline = Instant::now() + Duration::from_secs(30);
        loop {
            if let Some(status) = child.try_wait()? {
                return Ok(Output {
                    status,
                    stdout: fs::read(stdout)?,
                    stderr: fs::read(stderr)?,
                });
            }
            if Instant::now() >= deadline {
                child.kill()?;
                child.wait()?;
                return Err(std::io::Error::other("make database probe timed out"));
            }
            std::thread::sleep(Duration::from_millis(25));
        }
    }

    #[test]
    #[ignore = "requires GNU make and a private absolute TMPDIR on the Linux build host"]
    fn live_make_inventory_matches_snapshots() {
        let scratch = fs::canonicalize(std::env::var_os("TMPDIR").expect("set private TMPDIR"))
            .expect("private TMPDIR exists")
            .join(format!("manifest-inventory-{}", std::process::id()));
        let build = scratch.join("build");
        let build = build.to_str().unwrap();
        let prefix = format!("{build}/");
        let root = windrivers();
        let mut make = Command::new("/usr/bin/make");
        make.current_dir(&root)
            .args(["-pq", "--no-print-directory"])
            .args(["--eval=.PHONY: __inventory_probe", "--eval=__inventory_probe: ; @:"])
            .arg(format!("BUILD={build}"))
            .args(["WINDOWS_TEST_RUNNER=/bin/false", "__inventory_probe"])
            .env("WINEPREFIX", scratch.join("wine"))
            .env("LC_ALL", "C")
            .env_remove("MAKEFLAGS")
            .env_remove("MFLAGS")
            .env_remove("GNUMAKEFLAGS")
            .env_remove("MAKEFILES");
        let output = make_output(&mut make, &scratch).expect("run GNU make database probe");
        assert!(
            matches!(output.status.code(), Some(0 | 1)) && output.stderr.is_empty(),
            "make database probe failed ({}): {}",
            output.status,
            String::from_utf8_lossy(&output.stderr)
        );

        let database = String::from_utf8(output.stdout).unwrap();
        let rules = make_rules(&database);
        let programs = rules
            .iter()
            .filter_map(|(goal, rule)| {
                let program = goal.strip_prefix(&prefix)?;
                let basename = program.rsplit('/').next().unwrap();
                (basename.ends_with(".exe")
                    && (basename.starts_with("test_")
                        || rule.prerequisites.iter().any(|path| path.starts_with("tests/"))
                        || (basename.starts_with("osvgpu-")
                            && (basename.ends_with("-test.exe")
                                || basename.ends_with("-probe.exe")
                                || basename == "osvgpu-desktop-paint.exe")
                            && rule
                                .prerequisites
                                .iter()
                                .any(|path| path.starts_with("src/um/") && c_source(path)))))
                .then_some(program)
            })
            .collect();
        check_snapshot("Windows make target", MAKE_TARGETS, programs);

        let prerequisites = rules
            .values()
            .flat_map(|rule| rule.prerequisites.iter().copied())
            .filter(|path| path.starts_with("tests/") && c_source(path))
            .collect();
        let mut sources = BTreeSet::new();
        source_only(&root, &root.join("tests"), &prerequisites, &mut sources);
        check_snapshot(
            "entry-point source",
            SOURCE_ONLY,
            sources.iter().map(String::as_str).collect(),
        );

        let sweep = fs::read_to_string(root.join("tests/host/test_umd_sweep_cases.h")).unwrap();
        for (program, disposition, reason) in inventory_rows() {
            if disposition == "offline" {
                let (goal, _) = reason
                    .split_once(" runs this program. ")
                    .unwrap_or_else(|| panic!("offline program {program} must name its executing make goal"));
                assert!(
                    rules
                        .get(goal)
                        .is_some_and(|rule| recipe_runs(goal, rule, program, build, &sweep)),
                    "make goal {goal} does not run offline program {program}"
                );
            }
        }
    }
}

#[test]
fn qualification_gate_uses_registered_plans_and_artifact_targets() {
    let root = fixture("qualification");
    let tests = root.join("tests");
    let path = tests.join("firefox.test.toml");
    let mut firefox = REAL_MANIFEST
        .lines()
        .filter(|line| {
            !["program", "expected_exit", "legacy_exit_line", "judged", "collectors"]
                .iter()
                .any(|key| line.starts_with(key))
        })
        .collect::<Vec<_>>()
        .join("\n")
        .replace("d3d11-bgra-vertex", "firefox")
        .replace("session = \"system\"", "session = \"interactive\"")
        .replace("precondition = \"driver-code0\"", "precondition = \"desktop\"");
    firefox.push_str(
        r#"
qualification = "firefox"
judged = []
collectors = ["firefox_gpu_activity", "visible_canvas", "firefox_launch_boundary"]
"#,
    );
    let build = Path::new("../../build");
    let checked = || {
        let mut names = Vec::new();
        check_manifests(&root, build, |test, target| {
            assert_eq!(target, build.join("osvgpu-desktop-paint.exe"));
            names.push(test.name.clone());
            Ok::<_, String>(())
        })?;
        Ok::<_, rounds_core::manifests::Error>(names)
    };
    fs::write(&path, &firefox).unwrap();
    assert!(checked().unwrap().is_empty());

    for (from, to, reason) in [
        (
            "qualification = \"firefox\"",
            "qualification = \"unknown\"",
            "unknown variant",
        ),
        (
            "\nargs = []",
            "\nargs = [\"-Firefox\", \"C:/unapproved.exe\"]",
            "argument",
        ),
        ("\nargs = []", "\nargs = [\"--webgl\", \"3\"]", "argument"),
        ("\nargs = []", "\nargs = [\"--webgl\"]", "option/value"),
        (
            "\nargs = []",
            "\nargs = [\"--webgl\", \"2\", \"--webgl\", \"1\"]",
            "duplicate",
        ),
        ("judged = []", "judged = [\"^EXIT\"]", "no-program"),
        ("judged = []", "judged = []\nexpected_exit = 0", "no-program"),
        ("judged = []", "judged = []\nlegacy_exit_line = false", "no-program"),
        ("judged = []", "judged = []\nprogram = \"injected.exe\"", "no-program"),
        (
            "session = \"interactive\"",
            "session = \"system\"",
            "interactive desktop",
        ),
        (
            "precondition = \"desktop\"",
            "precondition = \"none\"",
            "interactive desktop",
        ),
        ("reference = \"none\"", "reference = \"warp\"", "interactive desktop"),
        ("\"visible_canvas\", ", "", "collectors"),
        ("\"visible_canvas\", ", "\"dwm_soak\", ", "collectors"),
        (
            "\"visible_canvas\", ",
            "\"visible_canvas\", \"visible_canvas\", ",
            "collectors",
        ),
    ] {
        fs::write(&path, firefox.replace(from, to)).unwrap();
        let error = checked().unwrap_err().to_string();
        assert!(error.contains(reason), "{to:?}: {error}");
    }
    fs::write(&path, firefox.replace("\nargs = []", "\nargs = [\"--webgl\", \"1\"]")).unwrap();
    assert!(checked().unwrap().is_empty());
    let other_path = tests.join("other.test.toml");
    let other = firefox.replace("name = \"firefox\"", "name = \"other\"");
    fs::write(&other_path, &other).unwrap();
    assert!(checked().unwrap().is_empty());
    fs::write(&path, &firefox).unwrap();
    assert!(checked().unwrap_err().to_string().contains("duplicate invocation"));
    let edge = other
        .replace("qualification = \"firefox\"", "qualification = \"edge-desktop\"")
        .replace(
            "[\"firefox_gpu_activity\", \"visible_canvas\", \"firefox_launch_boundary\"]",
            "[]",
        );
    fs::write(&other_path, &edge).unwrap();
    assert!(checked().unwrap().is_empty());
    fs::write(&other_path, edge.replace("steps = []", "steps = [\"run:firefox\"]")).unwrap();
    assert!(
        checked()
            .unwrap_err()
            .to_string()
            .contains("prerequisite has no program")
    );

    let paint = edge
        .replace("qualification = \"edge-desktop\"", "qualification = \"desktop-paint\"")
        .replace("collectors = []", "collectors = [\"desktop_paint_recovery\"]");
    fs::write(&other_path, &paint).unwrap();
    assert!(checked().unwrap_err().to_string().contains("artifact tests require"));
    let paint =
        format!("{paint}\nprogram = \"osvgpu-desktop-paint.exe\"\nexpected_exit = 0\nlegacy_exit_line = true\n");
    fs::write(&other_path, paint.replace("osvgpu-desktop-paint.exe", "wrong.exe")).unwrap();
    assert!(checked().unwrap_err().to_string().contains("built probe"));
    fs::write(&other_path, &paint).unwrap();
    assert_eq!(checked().unwrap(), ["other"]);
    let plain = paint
        .replace("name = \"other\"", "name = \"plain\"")
        .replace("qualification = \"desktop-paint\"\n", "")
        .replace("collectors = [\"desktop_paint_recovery\"]", "collectors = []");
    let plain_path = tests.join("plain.test.toml");
    fs::write(&plain_path, plain).unwrap();
    assert_eq!(checked().unwrap(), ["other", "plain"]);

    fs::write(&plain_path, paint.replace("name = \"other\"", "name = \"plain\"")).unwrap();
    assert!(
        checked()
            .unwrap_err()
            .to_string()
            .contains("duplicate invocation: other and plain")
    );

    fs::remove_dir_all(root).unwrap();
}

#[test]
fn qualification_registry_matches_design() {
    use rounds_core::manifests::VerdictOwner;
    let profiles = Profiles::load(&windrivers()).unwrap();
    let path = Path::new("x.test.toml");
    let base = r#"
schema = 1
name = "x"
profile = "default"
session = "interactive"
precondition = "desktop"
reference = "none"
reference_args = []
compare = []
timeout_s = 600
risk = "user-mode"
judged = []
cards = []
steps = []
"#;
    let rows = [
        (
            "firefox",
            r#"["--webgl", "1"]"#,
            false,
            r#"["visible_canvas", "firefox_launch_boundary", "firefox_gpu_activity"]"#,
        ),
        (
            "edge-desktop",
            r#"['--display', '\\.\DISPLAY2', '--seconds', '25']"#,
            false,
            "[]",
        ),
        ("desktop-updates", r#"['--display', '\\.\DISPLAY2']"#, false, "[]"),
        (
            "display-changes",
            r#"["--topologies", "clone,extend", "--resolutions", "640x480,800x600"]"#,
            false,
            "[]",
        ),
        (
            "window-drag",
            r#"["--attempts", "20", "--method", "sendinput", "--settle-ms", "800"]"#,
            false,
            "[]",
        ),
        (
            "flip-logon",
            r#"["--per-arm", "50", "--block", "10", "--logon-limit-s", "600"]"#,
            true,
            "[]",
        ),
        ("dwm-soak", r#"["--seconds", "180"]"#, true, r#"["dwm_soak"]"#),
        (
            "desktop-paint",
            r#"['--display', '\\.\DISPLAY2', '--budget-ms', '5000', '--watchdog-ms', '15000']"#,
            false,
            r#"["desktop_paint_recovery"]"#,
        ),
    ];
    for (name, args, cold, collectors) in rows {
        let artifact = name == "desktop-paint";
        let program = if artifact {
            "program = \"osvgpu-desktop-paint.exe\"\nexpected_exit = 0\nlegacy_exit_line = false\n"
        } else {
            ""
        };
        let text = format!(
            "{base}{program}qualification = {name:?}\nargs = {args}\ncold = {cold}\ncollectors = {collectors}\n"
        );
        let manifest = TestManifest::parse(path, &text, &profiles).unwrap();
        let plan = manifest.qualification.unwrap();
        assert_eq!(plan.has_program(), artifact, "{name}");
        assert_eq!(
            plan.verdict_owner(),
            if artifact || name == "dwm-soak" {
                VerdictOwner::Collector
            } else {
                VerdictOwner::Plan
            },
            "{name}"
        );
        if cold {
            assert!(
                TestManifest::parse(path, &text.replace("cold = true", "cold = false"), &profiles)
                    .unwrap_err()
                    .to_string()
                    .contains("cold boot")
            );
        }
        let invalid = match name {
            "edge-desktop" => Some(("'25'", "'601'")),
            "desktop-updates" => Some(("DISPLAY2", "DISPLAY0")),
            "display-changes" => Some(("clone,extend", "clone,unknown")),
            "window-drag" => Some(("\"20\"", "\"0\"")),
            "desktop-paint" => Some(("'15000'", "'600001'")),
            _ => None,
        };
        if let Some((from, to)) = invalid {
            assert!(
                TestManifest::parse(path, &text.replace(from, to), &profiles)
                    .unwrap_err()
                    .to_string()
                    .contains("argument")
            );
        }
    }
}
