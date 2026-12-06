use super::*;

const BINARY: &str = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
const JOB: &str = "run-20261206T150000Z-00000468";

#[test]
fn canonical_v1_key_changes_with_each_input() {
    let argv = ["--space here".into(), "".into(), "quote\"\\\n".into()];
    let input = KeyInput {
        binary_sha256: BINARY,
        argv: &argv,
        windows_build: [10, 0, 26100, 127],
        kind: Reference::Warp,
        description: "Microsoft WARP",
        vendor_id: 0x1414,
        device_id: 0xab,
        session: Session::System,
    };
    let (digest, text) = key(input).unwrap();
    assert_eq!(
        text,
        concat!(
            "rounds-reference-key v1\n",
            "test-binary 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n",
            "args [\"--space here\",\"\",\"quote\\\"\\\\\\n\"]\n",
            "windows-build 10.0.26100.127\n",
            "reference warp\n",
            "device Microsoft WARP|1414|00ab\n",
            "session system\n",
        )
    );
    assert_eq!(digest, crate::sha256(text.as_bytes()).unwrap());

    let reordered = [argv[1].clone(), argv[0].clone(), argv[2].clone()];
    let changed = [
        KeyInput {
            binary_sha256: &"a".repeat(64),
            ..input
        },
        KeyInput {
            argv: &reordered,
            ..input
        },
        KeyInput {
            argv: &argv[..1],
            ..input
        },
        KeyInput {
            windows_build: [11, 0, 26100, 127],
            ..input
        },
        KeyInput {
            windows_build: [10, 1, 26100, 127],
            ..input
        },
        KeyInput {
            windows_build: [10, 0, 26101, 127],
            ..input
        },
        KeyInput {
            windows_build: [10, 0, 26100, 128],
            ..input
        },
        KeyInput {
            kind: Reference::BasicRender,
            ..input
        },
        KeyInput {
            description: "Microsoft WARP ",
            ..input
        },
        KeyInput {
            vendor_id: 0x1415,
            ..input
        },
        KeyInput {
            device_id: 0xac,
            ..input
        },
        KeyInput {
            session: Session::Interactive,
            ..input
        },
    ];
    let mut keys = std::collections::BTreeSet::from([digest]);
    for (index, variant) in changed.into_iter().enumerate() {
        assert!(keys.insert(key(variant).unwrap().0), "input variation {index}");
    }
    assert!(
        key(KeyInput {
            kind: Reference::None,
            ..input
        })
        .is_err()
    );
    assert!(
        key(KeyInput {
            binary_sha256: "invalid",
            ..input
        })
        .is_err()
    );
    assert!(
        key(KeyInput {
            description: "two\nlines",
            ..input
        })
        .is_err()
    );
}

struct Fixture(PathBuf);

impl Fixture {
    fn new(name: &str) -> Self {
        let root = std::env::temp_dir().join(format!("reference-cache-{}-{name}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        Self(root)
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

fn capture() -> Capture {
    Capture {
        stdout: vec![0x80, b'\n'],
        stderr: vec![0, 0xff],
        exit_code: 0,
    }
}

#[test]
fn round_trip_keeps_first_publication_and_records_bytes() {
    let fixture = Fixture::new("roundtrip");
    let state = State::open(&fixture.0).unwrap();
    let source = state.path("output").unwrap();
    fs::create_dir_all(source.join("nested")).unwrap();
    fs::write(source.join("nested/pixels.bin"), [0, 0xff]).unwrap();
    assert!(lookup(&state, BINARY).unwrap().is_none());

    let entry = publish(&state, BINARY, JOB, &capture(), Some(&source)).unwrap();
    let path = state.path(format!("artifacts/references/{BINARY}")).unwrap();
    assert_eq!(entry.files, path.join("files"));
    assert_eq!(entry.capture, capture());
    fs::remove_dir_all(source).unwrap();

    let replacement = Capture {
        stdout: vec![],
        stderr: vec![],
        exit_code: 1,
    };
    let winner = publish(&state, BINARY, JOB, &replacement, None).unwrap();
    assert_eq!(winner.capture, capture());
    let reread = lookup(&state, BINARY).unwrap().unwrap();
    assert_eq!(reread.capture, capture());
    assert_eq!(fs::read(reread.files.join("nested/pixels.bin")).unwrap(), [0, 0xff]);
    assert_eq!(fs::read_dir(path.parent().unwrap()).unwrap().count(), 1);
    let ledger = state.ledger().unwrap();
    let events: Vec<_> = ledger
        .events()
        .iter()
        .filter(|event| event.kind == "reference")
        .collect();
    assert_eq!(
        events.iter().map(|event| event.op).collect::<Vec<_>>(),
        [Op::Intent, Op::Created]
    );
    assert_eq!(events[1].path.as_deref(), Some(path.as_path()));
    assert_eq!(events[1].id, BINARY);
    assert_eq!(events[1].bytes, Some(crate::job::directory_size(&path).unwrap()));
}

#[test]
fn staging_is_invisible_and_failure_leaves_no_entry() {
    let fixture = Fixture::new("staging");
    let state = State::open(&fixture.0).unwrap();
    let destination = entry_path(&state, BINARY).unwrap();
    let error = publish_entry(&state, BINARY, JOB, |partial| {
        state.json(partial.join("capture.json"), &capture())?;
        assert!(!destination.exists());
        assert!(lookup(&state, BINARY)?.is_none());
        assert_eq!(state.ledger()?.events()[0].op, Op::Intent);
        Err(io::Error::other("interrupted while writing files"))
    })
    .unwrap_err();
    assert_eq!(error.to_string(), "interrupted while writing files");
    assert_eq!(fs::read_dir(destination.parent().unwrap()).unwrap().count(), 0);
    let entry = publish(&state, BINARY, JOB, &capture(), None).unwrap();
    assert_eq!(fs::read_dir(entry.files).unwrap().count(), 0);
}
