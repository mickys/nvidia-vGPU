use super::*;
use rounds_core::exchange::Exchange;

#[derive(Default)]
struct Fake {
    mutations: Vec<Vec<String>>,
}

impl Commands for Fake {
    fn run(&mut self, args: &[&str]) -> io::Result<Exchange> {
        self.run_with_timeout(args, Duration::from_secs(30))
    }

    fn run_with_timeout(&mut self, argv: &[&str], timeout: Duration) -> io::Result<Exchange> {
        assert!(timeout > Duration::ZERO && timeout <= media::TIMEOUT);
        let stdout = match argv {
            ["virsh", "dumpxml", "--inactive", "vgpu-round-c01" | "vgpu-round-c02"] => "<domain/>",
            ["virsh", "change-media", ..] => {
                self.mutations.push(argv.iter().map(|arg| (*arg).into()).collect());
                ""
            }
            _ => panic!("unexpected command {argv:?}"),
        };
        Ok(Exchange {
            argv: argv.iter().map(|arg| (*arg).into()).collect(),
            stdin_sha256: None,
            stdout: Some(stdout.into()),
            stderr: None,
            exit: Some(0),
            ..Exchange::default()
        })
    }
}

fn fixture(name: &str) -> (PathBuf, Fake, String) {
    let root = std::env::temp_dir().join(format!("fu552-{name}-{}", std::process::id()));
    for slot in [root.join("slots/c01"), root.join("slots/c02")] {
        fs::create_dir_all(&slot).unwrap();
        fs::write(slot.join("slot.json"), "{}").unwrap();
    }
    fs::write(root.join("ledger.lock"), []).unwrap();
    fs::write(
        root.join("ledger.jsonl"),
        "{\"id\":\"custody/rounds\",\"kind\":\"custody\",\"op\":\"created\",\"seq\":1}\n",
    )
    .unwrap();
    let mut fake = Fake::default();
    let (fingerprint, _) = sample_child(&root, &mut fake, &|| false, "c01").unwrap();
    (root, fake, fingerprint)
}

#[test]
fn guarded_media_replays_live_sata_insert_and_eject() {
    let (root, mut fake, fingerprint) = fixture("media");
    let slot = root.join("slots/c01");
    let path = media::wire_path("c01");
    let put = |fake: &mut Fake, digest: &str| {
        let (input, mut peer) = std::os::unix::net::UnixStream::pair().unwrap();
        peer.write_all(b"iso").unwrap();
        media::put(
            &root,
            [&path, "3", digest],
            move || input,
            fake,
            Some(&fingerprint),
            media::TIMEOUT,
        )
        .unwrap()
    };
    let (exit, _) = put(&mut fake, &"0".repeat(64));
    assert_eq!(exit, 2);
    assert!(!slot.join("media").exists());
    let digest = rounds_core::sha256(&b"iso"[..]).unwrap();
    let (exit, staged) = put(&mut fake, &digest);
    assert_eq!(exit, 0);
    assert_eq!(staged["edi_fingerprint"], fingerprint);
    assert_eq!(fs::read(slot.join("media/candidate.iso")).unwrap(), b"iso");

    let insert = ["media", "insert", "c01", &path, &digest];
    let wrong_slot = ["media", "insert", "c02", &path, &digest];
    let bad = fingerprint.replace("\"child_seq\":null", "\"child_seq\":42");
    let (exit, refused) = guarded_dispatch(&root, &insert, &mut fake, &|| false, Some(&bad)).unwrap();
    assert_eq!(exit, 2);
    assert_eq!(refused["refused_reason"], "foreign-change");
    let (fingerprint_c02, _) = sample_child(&root, &mut fake, &|| false, "c02").unwrap();
    let (exit, _) = guarded_dispatch(&root, &wrong_slot, &mut fake, &|| false, Some(&fingerprint_c02)).unwrap();
    assert_eq!(exit, 2);
    assert!(fake.mutations.is_empty());

    assert_eq!(
        guarded_dispatch(&root, &insert, &mut fake, &|| false, None)
            .unwrap_err()
            .kind(),
        io::ErrorKind::PermissionDenied
    );
    let candidate = slot.join("media/candidate.iso");
    fs::write(&candidate, b"bad").unwrap();
    let (exit, reply) = guarded_dispatch(&root, &insert, &mut fake, &|| false, Some(&fingerprint)).unwrap();
    assert_eq!(exit, 2);
    assert_eq!(reply["refused_reason"], "managed ISO digest differs");
    assert!(fake.mutations.is_empty());

    assert_eq!(put(&mut fake, &digest).0, 0);
    // The slot still has the prior artifact staged when the next artifact is requested.
    let next_digest = rounds_core::sha256(&b"new"[..]).unwrap();
    let stale = ["media", "insert", "c01", &path, &next_digest];
    let (exit, reply) = guarded_dispatch(&root, &stale, &mut fake, &|| false, Some(&fingerprint)).unwrap();
    assert_eq!(exit, 2);
    assert_eq!(reply["refused_reason"], "managed ISO digest differs");
    assert!(fake.mutations.is_empty());

    let (exit, attached) = guarded_dispatch(&root, &insert, &mut fake, &|| false, Some(&fingerprint)).unwrap();
    assert_eq!(exit, 0);
    let after_insert = attached["edi_fingerprint"].as_str().unwrap();
    let eject = ["media", "eject", "c01"];
    let (exit, detached) = guarded_dispatch(&root, &eject, &mut fake, &|| false, Some(after_insert)).unwrap();
    assert_eq!(exit, 0);
    assert_eq!(detached["edi_fingerprint"], fingerprint);

    let legacy: Value =
        serde_json::from_str(include_str!("../../../../tests/fixtures/host/fu552-legacy-media.json")).unwrap();
    let mut argv: Vec<Vec<String>> = serde_json::from_value(legacy["argv"].clone()).unwrap();
    for row in &mut argv {
        row[2] = "vgpu-round-c01".into();
    }
    argv[0][4] = slot
        .canonicalize()
        .unwrap()
        .join("media/candidate.iso")
        .display()
        .to_string();
    assert_eq!(fake.mutations, argv);
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn guarded_put_times_out_with_partial_payload_and_stdin_open() {
    use std::os::unix::net::UnixStream;

    let (root, mut fake, fingerprint) = fixture("partial");
    let slot = root.join("slots/c01");
    let path = media::wire_path("c01");
    let digest = rounds_core::sha256(&b"iso"[..]).unwrap();
    let (input, mut peer) = UnixStream::pair().unwrap();
    peer.write_all(b"i").unwrap();
    // Bound a regressed blocking implementation too, while keeping stdin open
    // well past the request's deadline.
    let peer = std::thread::spawn(move || {
        let _ = peer.set_read_timeout(Some(Duration::from_secs(2)));
        let _ = peer.read(&mut [0]);
    });
    let start = std::time::Instant::now();
    let result = media::put(
        &root,
        [&path, "3", &digest],
        move || input,
        &mut fake,
        Some(&fingerprint),
        Duration::from_millis(100),
    );
    assert!(
        start.elapsed() < Duration::from_secs(1),
        "slot remained locked until EOF"
    );
    let error = result.unwrap_err();
    assert_eq!(error.kind(), io::ErrorKind::TimedOut);
    assert!(!slot.join("media").exists());
    let _lock = lifecycle::lock(&slot.join("slot.json"), Duration::from_millis(100), &|| false).unwrap();
    peer.join().unwrap();
    fs::remove_dir_all(root).unwrap();
}
