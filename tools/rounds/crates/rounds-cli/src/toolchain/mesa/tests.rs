use super::*;
use rounds_core::sha256_file;
use std::os::unix::fs::PermissionsExt;
use std::sync::atomic::{AtomicUsize, Ordering};

const LEGACY: &str = include_str!("../../../../../tests/fixtures/mesa-prepare/legacy.json");
const PORTABILITY_PATCH: &str = include_str!("../../../../../../../windrivers2/tools/patches/mesa-26.3-nak-only.patch");
const DRIVER: &str = "1111111111111111111111111111111111111111111111111111111111111111";

struct Fixture(PathBuf);

impl Fixture {
    fn new() -> Self {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let id = NEXT.fetch_add(1, Ordering::Relaxed);
        let path = std::env::temp_dir().join(format!("mesa-prepare-{}-{id}", std::process::id()));
        fs::create_dir(&path).unwrap();
        for dir in [
            "src/.git",
            "src/tools/rounds/config",
            "tmp/toolchain",
            "mesa",
            "vkd3d",
            "tools",
        ] {
            fs::create_dir_all(path.join(dir)).unwrap();
        }
        fs::write(
            path.join("src/tools/rounds/config/rounds.toml"),
            format!("[toolchain]\ndriver = '{DRIVER}'\n"),
        )
        .unwrap();
        Self(path)
    }

    fn tool(&self, key: &str, body: &str) -> Pin {
        let path = self.0.join("tools").join(key);
        fs::write(&path, format!("#!/bin/sh\nset -eu\n{body}\n")).unwrap();
        fs::set_permissions(&path, fs::Permissions::from_mode(0o700)).unwrap();
        self.pin(path)
    }

    fn pin(&self, path: PathBuf) -> Pin {
        Pin {
            sha256: sha256_file(&path).unwrap(),
            path,
        }
    }

    fn recipe(&self, mode: Mode, arch: Arch) -> Recipe {
        let (mingw, ..) = arch.settings();
        let mut tools = BTreeMap::new();
        let mut add = |tool: &str, body: &str| {
            tools.insert(tool.to_owned(), self.tool(tool, body));
        };
        add(
            "git",
            r#"case "$3" in
          rev-parse) printf '%s\n' "${6%\^\{commit\}}" ;;
          archive) printf '%s\n' "$7" > "$6" ;;
          *) exit 11 ;;
        esac"#,
        );
        let patch = self.0.join("recorded.patch");
        fs::write(&patch, PORTABILITY_PATCH).unwrap();
        add(
            "tar",
            &format!(
                r#"case "$4" in
          */mesa-source)
            /bin/mkdir -p "$4/src/nouveau/compiler" "$4/.gitlab-ci" "$4/bin/ci"
            printf '# scratch Mesa\n' > "$4/src/nouveau/compiler/meson.build"
            /bin/ln -s ../bin/ci "$4/.gitlab-ci/bin" ;;
          */project-source)
            /bin/mkdir -p "$4/windrivers2/tools/patches" "$4/windrivers2/src/compiler" "$4/windrivers2/include"
            /bin/cp '{}' "$4/windrivers2/tools/patches/mesa-26.3-nak-only.patch"
            for file in src/compiler/compiler.c src/compiler/compiler.def src/compiler/osvgpu_ubo.inc src/shader.c tools/nak_shader_probe.c; do
                printf 'fixture\n' > "$4/windrivers2/$file"
            done ;;
          */vkd3d-source)
            IFS= read -r revision < "$2"
            test "$revision" = 2222222222222222222222222222222222222222
            /bin/mkdir -p "$4/include"
            printf 'fixture from %s\n' "$revision" > "$4/include/vkd3d_shader.h" ;;
          *) exit 12 ;;
        esac"#,
                patch.display()
            ),
        );
        for tool in ["rustc", "pkg-config", "mesa_clc", "spirv-as", "spirv-val"] {
            add(tool, ":");
        }
        for tool in MESON_HOST_TOOLS {
            add(
                tool,
                r#"test "$1" = --version
printf 'fixture version\n'"#,
            );
        }
        for suffix in ["gcc-posix", "g++-posix", "ar", "strip", "windres"] {
            add(&format!("{mingw}-{suffix}"), ":");
        }
        add(
            "patch",
            r#"test "$1" = --batch && test "$2" = -p1 && test "$3" = -i && test -f "$4"
printf '# patched\n' >> src/nouveau/compiler/meson.build"#,
        );
        add(
            "meson",
            r#"test "$1" = setup && test -f "$3/src/nouveau/compiler/meson.build"
test "$LIBCLANG_PATH" = "${0%/*}/libclang.so"
IFS= read -r library < "$LIBCLANG_PATH"
test "$library" = 'pinned libclang fixture'
test -f "$5" && test -f "$7"
/bin/mkdir -p "$2/meson-private"
printf 'setup fixture\n' > "$2/meson-private/coredata.dat"
printf 'meson fixture ran\n'"#,
        );
        let pe = serde_json::from_str::<serde_json::Value>(LEGACY).unwrap();
        let pe = pe["pe_stdout"]
            .as_str()
            .unwrap()
            .replace("pei-x86-64", arch.settings().3);
        add(
            &format!("{mingw}-objdump"),
            &format!("test \"$1\" = -p && test -f \"$2\"\nprintf '%s' '{pe}'"),
        );
        add(
            &format!("{mingw}-dlltool"),
            r#"test "$*" = '--deterministic-libraries -t vkd3d -d vkd3d-shader.def -l libvkd3d-shader.dll.a'
/bin/cp "$5" "$7""#,
        );
        let library = |name| {
            let path = self.0.join(name);
            fs::write(&path, "frontend fixture").unwrap();
            self.pin(path)
        };
        tools.retain(|key, _| match mode {
            Mode::Attach => matches!(key.as_str(), "git" | "tar"),
            Mode::Full => key != "patch" && !key.ends_with("-objdump") && !key.ends_with("-dlltool"),
            Mode::Standalone => !matches!(key.as_str(), "mesa_clc" | "spirv-as" | "spirv-val"),
        });
        if mode != Mode::Attach {
            let path = self.0.join("tools/libclang.so");
            fs::write(&path, "pinned libclang fixture\n").unwrap();
            tools.insert(LIBCLANG.into(), self.pin(path));
        }
        Recipe {
            project_commit: "1".repeat(40),
            mesa_commit: MESA_26_3.into(),
            vkd3d_commit: "2".repeat(40),
            arch,
            tools,
            host_frontend: (mode != Mode::Standalone).then(|| library("libvkd3d-shader.so")),
            windows_frontend: (mode != Mode::Standalone).then(|| library("libvkd3d-shader.dll.a")),
            frontend_dll: (mode == Mode::Standalone).then(|| library("libvkd3d-shader-1.dll")),
        }
    }

    fn run(&self, mode: Mode, out: &Path, recipe: &Recipe) -> io::Result<PathBuf> {
        let state = State::open(&self.0)?;
        let recipe_path = self.0.join("recipe.toml");
        fs::write(&recipe_path, toml::to_string(recipe).unwrap())?;
        let mode = match mode {
            Mode::Attach => "attach",
            Mode::Standalone => "standalone",
            Mode::Full => "full",
        };
        let args = [
            "--mode".into(),
            mode.into(),
            "--out".into(),
            out.into(),
            "--mesa".into(),
            self.0.join("mesa").into(),
            "--vkd3d".into(),
            self.0.join("vkd3d").into(),
            "--recipe".into(),
            recipe_path.into(),
        ];
        execute_verified(&state, &self.0, &args, None, Instant::now() + TIMEOUT)
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

fn legacy() -> serde_json::Value {
    serde_json::from_str(LEGACY).unwrap()
}

fn compare_config(out: &Path, recipe: &Recipe, mode: &str) {
    let tape = legacy();
    let old_out = if mode == "standalone" {
        "@LEGACY@/standalone"
    } else {
        "@LEGACY@/project/windrivers2/build"
    };
    for file in ["native.ini", "windows.ini"] {
        let key = format!("{old_out}/compiler-config/{file}");
        let mut expected = tape[mode]["files"][&key]
            .as_str()
            .unwrap()
            .replace(old_out, &name(out))
            .replace("@LEGACY@/vkd3d", &name(&out.join("vkd3d-source")))
            .replace(
                "@LEGACY@/project/windrivers2",
                &name(&out.join("project-source/windrivers2")),
            )
            .replace("@LEGACY@/rustc", &name(&recipe.tools["rustc"].path));
        for (tool, pin) in &recipe.tools {
            expected = expected.replace(&format!("'{tool}'"), &quote(&pin.path));
        }
        assert_eq!(
            fs::read_to_string(out.join("compiler-config").join(file)).unwrap(),
            expected
        );
    }
}

fn compare_meson(receipt: &Path, mode: &str) {
    let document: serde_json::Value = serde_json::from_slice(&fs::read(receipt).unwrap()).unwrap();
    let fixture = legacy();
    let commands = document["argv"].as_array().unwrap();
    for (argv, tool) in commands.iter().zip(MESON_HOST_TOOLS) {
        assert!(argv[0].as_str().unwrap().ends_with(&format!("/{tool}")));
        assert_eq!(&argv[1], "--version");
    }
    let new = document["argv"].as_array().unwrap().last().unwrap().as_array().unwrap();
    let old = &fixture[mode]["calls"].as_array().unwrap().last().unwrap()["argv"];
    assert_eq!(new[8..new.len() - 1], old.as_array().unwrap()[8..]);
    assert_eq!(new.last().unwrap(), "--wrap-mode=nodownload");
    assert_eq!(&new[1], "setup");
    assert_eq!(&new[4], "--cross-file");
    assert_eq!(&new[6], "--native-file");
}

#[test]
fn standalone_archive_patch_meson_and_definitions_are_deterministic() {
    let legacy = legacy();
    let fixture = Fixture::new();
    let recipe = fixture.recipe(Mode::Standalone, Arch::Amd64);
    let mut previous = None;
    for dir in ["first", "second"] {
        let out = fixture.0.join("tmp").join(dir);
        let receipt = fixture.run(Mode::Standalone, &out, &recipe).unwrap();
        compare_meson(&receipt, "standalone");
        compare_config(&out, &recipe, "standalone");
        let receipt: serde_json::Value = serde_json::from_slice(&fs::read(receipt).unwrap()).unwrap();
        assert_eq!(receipt["inputs"]["mesa_commit"], MESA_26_3);
        assert_eq!(receipt["portability_patch_sha256"], PATCH_SHA);
        let archive = receipt["argv"]
            .as_array()
            .unwrap()
            .iter()
            .find(|argv| {
                argv.as_array()
                    .unwrap()
                    .iter()
                    .any(|arg| arg == "windrivers2/src/compiler")
            })
            .unwrap();
        assert!(
            archive
                .as_array()
                .unwrap()
                .iter()
                .any(|arg| arg == "windrivers2/tools/patches/mesa-26.3-nak-only.patch")
        );
        assert!(
            out.join("project-source/windrivers2/src/compiler/osvgpu_ubo.inc")
                .is_file()
        );
        for path in ["compiler-config/windows.ini", "frontend/vkd3d-shader.def", TARGET_FILE] {
            let path = if path == TARGET_FILE {
                format!("mesa-source/{path}")
            } else {
                path.to_owned()
            };
            assert_eq!(receipt["files"][&path], sha256_file(out.join(&path)).unwrap());
        }

        let imports = fs::read_to_string(out.join("frontend/vkd3d-shader.def")).unwrap();
        assert_eq!(
            imports,
            legacy["standalone"]["files"]["@LEGACY@/standalone/frontend/vkd3d-shader.def"]
                .as_str()
                .unwrap()
        );
        assert_eq!(
            fs::read(out.join("frontend/libvkd3d-shader.dll.a")).unwrap(),
            imports.as_bytes()
        );
        let bridge = fs::read_to_string(out.join("mesa-source").join(TARGET_FILE)).unwrap();
        assert!(bridge.contains("# patched"));
        assert_eq!(target_count(&bridge), (0, 1));
        let windows = fs::read_to_string(out.join("compiler-config/windows.ini")).unwrap();
        let native = fs::read_to_string(out.join("compiler-config/native.ini")).unwrap();
        let normalize = |text: String| text.replace(&name(&out), "@OUT@");
        assert!(windows.contains(&format!("-ffile-prefix-map={}/=/osvgpu-build/", out.display())));
        assert!(windows.contains("remap-path-prefix="));
        assert!(windows.contains("--target=x86_64-pc-windows-gnu"));
        let outputs = (normalize(windows), normalize(native), normalize(bridge), imports);
        if let Some(previous) = &previous {
            assert_eq!(previous, &outputs);
        }
        previous = Some(outputs);
    }
}

#[test]
fn attach_and_full_preserve_legacy_target_and_setup_contract() {
    let fixture = Fixture::new();
    let legacy = legacy();
    let old = legacy["attach"]["files"]
        .as_object()
        .unwrap()
        .values()
        .next()
        .unwrap()
        .as_str()
        .unwrap();
    for (mode, dir) in [(Mode::Attach, "attach"), (Mode::Full, "full")] {
        let recipe = fixture.recipe(mode, Arch::Amd64);
        let out = fixture.0.join("tmp").join(dir);
        let receipt = fixture.run(mode, &out, &recipe).unwrap();
        let target = out.join("mesa-source").join(TARGET_FILE);
        let attached = fs::read_to_string(&target).unwrap();
        for fragment in [
            "executable('osvgpu-nak-probe',",
            "shared_library('osvgpu-shader-compiler',",
            DEPS,
            "link_language : 'cpp'",
            "c_args : ['-DOSVGPU_COMPILER_BUILD=1']",
        ] {
            assert!(old.contains(fragment) && attached.contains(fragment), "{fragment}");
        }
        assert!(attached.contains(&name(&recipe.host_frontend.as_ref().unwrap().path)));
        assert!(attached.contains(&name(&recipe.windows_frontend.as_ref().unwrap().path)));
        let expected = attachment(
            mode,
            &out.join("project-source/windrivers2"),
            &out.join("vkd3d-source/include"),
            &out,
            &recipe,
        );
        add_targets(&target, &expected).unwrap();
        assert_eq!(fs::read_to_string(&target).unwrap(), attached);
        assert_eq!(target_count(&attached), (1, 1));
        if mode == Mode::Full {
            compare_meson(&receipt, dir);
            compare_config(&out, &recipe, dir);
        }
    }
}

#[test]
fn rejects_unpinned_mesa_revision() {
    let fixture = Fixture::new();
    let mut recipe = fixture.recipe(Mode::Standalone, Arch::Amd64);
    let wrong = fixture.0.join("tmp/wrong-revision");
    recipe.mesa_commit = "3".repeat(40);
    let error = fixture.run(Mode::Standalone, &wrong, &recipe).unwrap_err();
    assert!(error.to_string().contains("pinned Mesa"));
    assert!(!wrong.exists());
}

#[test]
fn rejects_substituted_git_revision() {
    let fixture = Fixture::new();
    let mut recipe = fixture.recipe(Mode::Attach, Arch::Amd64);
    recipe.tools.insert(
        "git".into(),
        fixture.tool("git", "printf '3333333333333333333333333333333333333333\\n'"),
    );
    let out = fixture.0.join("tmp/wrong-commit");
    let error = fixture.run(Mode::Attach, &out, &recipe).unwrap_err();
    assert!(error.to_string().contains("resolved revision differs"));
    assert!(!out.exists());
}

#[test]
fn rejects_substituted_patch_before_setup() {
    let fixture = Fixture::new();
    let recipe = fixture.recipe(Mode::Standalone, Arch::Amd64);
    fs::write(fixture.0.join("recorded.patch"), "substituted").unwrap();
    let wrong = fixture.0.join("tmp/wrong-patch");
    let error = fixture.run(Mode::Standalone, &wrong, &recipe).unwrap_err();
    assert!(error.to_string().contains("patch does not match"));
    assert!(!wrong.exists());
}

#[test]
fn rejects_unpinned_tool_and_frontend() {
    let fixture = Fixture::new();
    let mut recipe = fixture.recipe(Mode::Attach, Arch::Amd64);
    let out = fixture.0.join("tmp/output");
    let git = recipe.tools.remove("git").unwrap();
    assert!(
        fixture
            .run(Mode::Attach, &out, &recipe)
            .unwrap_err()
            .to_string()
            .contains("missing pinned tool git")
    );
    recipe.tools.insert("git".into(), git);
    fs::write(&recipe.tools["git"].path, "mutated executable").unwrap();
    assert!(
        fixture
            .run(Mode::Attach, &out, &recipe)
            .unwrap_err()
            .to_string()
            .contains("invalid input pin")
    );
    let git = fixture.tool("git", ":");
    recipe.tools.insert("git".into(), git);
    fs::write(&recipe.host_frontend.as_ref().unwrap().path, "mutated frontend").unwrap();
    assert!(
        fixture
            .run(Mode::Attach, &out, &recipe)
            .unwrap_err()
            .to_string()
            .contains("invalid input pin")
    );
    assert!(!out.exists());
}

#[test]
fn rejects_wrong_architecture_and_missing_exports() {
    let fixture = Fixture::new();
    for mode in [Mode::Full, Mode::Attach] {
        let recipe = fixture.recipe(mode, Arch::X86);
        assert!(
            fixture
                .run(mode, &fixture.0.join("tmp/unsupported32"), &recipe)
                .unwrap_err()
                .to_string()
                .contains("require amd64")
        );
    }
    let pe = legacy();
    let pe = pe["pe_stdout"].as_str().unwrap();
    let mut recipe = fixture.recipe(Mode::Standalone, Arch::X86);
    fixture
        .run(Mode::Standalone, &fixture.0.join("tmp/x86-ok"), &recipe)
        .unwrap();
    for (dir, output, arch) in [
        ("wrong-arch", pe.to_owned(), Arch::X86),
        (
            "missing-export",
            pe.replace("vkd3d_shader_free_messages", "unrelated_export"),
            Arch::Amd64,
        ),
    ] {
        recipe = fixture.recipe(Mode::Standalone, arch);
        let tool = format!("{}-objdump", arch.settings().0);
        recipe
            .tools
            .insert(tool.clone(), fixture.tool(&tool, &format!("printf '%s' '{output}'")));
        let out = fixture.0.join("tmp").join(dir);
        assert!(
            fixture
                .run(Mode::Standalone, &out, &recipe)
                .unwrap_err()
                .to_string()
                .contains("wrong PE format or missing")
        );
        assert!(!out.exists());
    }
}

#[test]
fn refuses_nonempty_shared_aliased_and_unrepresentable_outputs() {
    let fixture = Fixture::new();
    let recipe = fixture.recipe(Mode::Attach, Arch::Amd64);
    let tmp = fixture.0.join("tmp");
    let populated = tmp.join("populated");
    fs::create_dir(&populated).unwrap();
    fs::write(populated.join("keep"), "evidence").unwrap();
    let shared = tmp.join("shared");
    fs::create_dir(&shared).unwrap();
    fs::set_permissions(&shared, fs::Permissions::from_mode(0o777)).unwrap();
    let alias = tmp.join("alias");
    symlink(fixture.0.join("mesa"), &alias).unwrap();
    for path in [
        populated.clone(),
        shared,
        alias,
        tmp.join("quo'te"),
        tmp.join("./dot"),
        fixture.0.join("outside"),
        tmp.join("toolchain/out"),
    ] {
        assert!(fixture.run(Mode::Attach, &path, &recipe).is_err(), "{}", path.display());
    }
    assert_eq!(fs::read_to_string(populated.join("keep")).unwrap(), "evidence");
}

#[test]
fn tool_failure_preserves_diagnostics_without_publication() {
    let fixture = Fixture::new();
    let mut recipe = fixture.recipe(Mode::Full, Arch::Amd64);
    recipe.tools.insert(
        "meson".into(),
        fixture.tool(
            "meson",
            r#"/bin/mkdir -p "$2/meson-private"
printf 'setup fixture\n' > "$2/meson-private/coredata.dat"
printf 'forced setup failure\n' >&2
exit 19"#,
        ),
    );
    let out = fixture.0.join("tmp/failed");
    let error = fixture.run(Mode::Full, &out, &recipe).unwrap_err();
    assert!(error.to_string().contains("meson failed (Some(19)"));
    let error = error.to_string();
    let (_, log) = error.rsplit_once("; diagnostics: ").unwrap();
    let log = Path::new(log);
    assert!(fs::read_to_string(log).unwrap().contains("forced setup failure"));
    assert!(!log.with_file_name("preparation.json").exists());
    assert!(!out.exists());
}

#[test]
fn meson_setup_requires_pinned_working_host_tools() {
    let fixture = Fixture::new();
    let out = fixture.0.join("tmp/output");
    for tool in MESON_HOST_TOOLS {
        let mut recipe = fixture.recipe(Mode::Full, Arch::Amd64);
        recipe.tools.remove(tool);
        let error = fixture.run(Mode::Full, &out, &recipe).unwrap_err();
        assert!(error.to_string().contains(&format!("missing pinned tool {tool}")));
        recipe.tools.insert(tool.into(), fixture.tool(tool, "exit 21"));
        let error = fixture.run(Mode::Full, &out, &recipe).unwrap_err();
        assert!(error.to_string().contains(&format!("{tool} failed (Some(21)")));
        assert!(!out.exists());
    }
}

#[test]
fn meson_setup_requires_pinned_libclang_in_both_modes() {
    let fixture = Fixture::new();
    let out = fixture.0.join("tmp/output");
    for mode in [Mode::Full, Mode::Standalone] {
        let mut recipe = fixture.recipe(mode, Arch::Amd64);
        let pin = recipe.tools.remove(LIBCLANG).unwrap();
        let error = fixture.run(mode, &out, &recipe).unwrap_err();
        assert!(error.to_string().contains("missing pinned tool libclang"));
        fs::write(&pin.path, "changed libclang fixture\n").unwrap();
        recipe.tools.insert(LIBCLANG.into(), pin);
        let error = fixture.run(mode, &out, &recipe).unwrap_err();
        assert!(error.to_string().contains("invalid input pin"));
        assert!(!out.exists());
    }
}

#[test]
fn archived_mesa_link_and_vkd3d_revision_are_preserved() {
    let fixture = Fixture::new();
    let out = fixture.0.join("tmp/output");
    let recipe = fixture.recipe(Mode::Attach, Arch::Amd64);
    let receipt = fixture.run(Mode::Attach, &out, &recipe).unwrap();
    let link = "mesa-source/.gitlab-ci/bin";
    assert_eq!(fs::read_link(out.join(link)).unwrap(), Path::new("../bin/ci"));
    assert!(out.join(link).is_dir());
    let receipt: serde_json::Value = serde_json::from_slice(&fs::read(receipt).unwrap()).unwrap();
    assert_eq!(receipt["files"][link], sha256(&b"../bin/ci"[..]).unwrap());
    assert_eq!(
        fs::read_to_string(out.join("vkd3d-source/include/vkd3d_shader.h")).unwrap(),
        format!("fixture from {}\n", recipe.vkd3d_commit)
    );
}

#[test]
fn refuses_absolute_and_escaping_archive_links() {
    let fixture = Fixture::new();
    let root = fixture.0.join("mesa");
    let nested = root.join(".gitlab-ci");
    fs::create_dir(&nested).unwrap();
    let link = nested.join("bin");
    symlink(".", root.join("alias")).unwrap();
    for target in [
        root.join(".gitlab-ci"),
        PathBuf::from("../../vkd3d"),
        PathBuf::from("../alias/../vkd3d"),
    ] {
        symlink(target, &link).unwrap();
        assert!(
            ensure_source_tree(&root, &root)
                .unwrap_err()
                .to_string()
                .contains("unsafe symlink")
        );
        assert!(collect(&root, &root, &fixture.0, &mut BTreeMap::new(), Instant::now() + TIMEOUT).is_err());
        fs::remove_file(&link).unwrap();
    }
}

#[test]
fn expired_preparation_does_not_start_tools() {
    let fixture = Fixture::new();
    let recipe = fixture.recipe(Mode::Attach, Arch::Amd64);
    let path = &recipe.tools["git"].path;
    assert_eq!(
        digest(path, Instant::now() - Duration::from_secs(1))
            .unwrap_err()
            .kind(),
        io::ErrorKind::TimedOut
    );
}

#[test]
fn unavailable_git_pin_is_refused_and_spawn_failure_is_infra() {
    let fixture = Fixture::new();
    let out = fixture.0.join("tmp/output");
    let mut recipe = fixture.recipe(Mode::Attach, Arch::Amd64);
    recipe.tools.insert("git".into(), fixture.tool("git", "exit 1"));
    let error = fixture.run(Mode::Attach, &out, &recipe).unwrap_err();
    assert_eq!(error.kind(), io::ErrorKind::InvalidData);
    assert!(error.to_string().contains("pinned Git revision is unavailable"));
    let pin = recipe.tools.get_mut("git").unwrap();
    fs::write(&pin.path, "#!/nonexistent-mesa-fixture-interpreter\n").unwrap();
    pin.sha256 = sha256_file(&pin.path).unwrap();
    let error = fixture.run(Mode::Attach, &out, &recipe).unwrap_err();
    assert_eq!(error.kind(), io::ErrorKind::Other);
    assert!(!out.exists());
}
