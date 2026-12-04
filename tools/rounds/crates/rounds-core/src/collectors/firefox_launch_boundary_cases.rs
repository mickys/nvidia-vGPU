use super::*;
use serde_json::Value;

const CASES: &str = include_str!("../../../../tests/fixtures/collectors/firefox_launch_boundary/cases.jsonl");

fn fixture_input(files: &Value, native: bool) -> Input<'_> {
    let file = |name| files[name].as_str().unwrap();
    Input {
        capture: file("capture.json"),
        journal: file("journal.json"),
        kernel_etl: file("kernel.etl").as_bytes(),
        ci_evtx: file("ci.evtx").as_bytes(),
        kernel_xml: file("kernel.xml.txt").as_bytes(),
        ci_xml: file("ci.xml.txt").as_bytes(),
        receipt: files["launch-receipt.json"].as_str(),
        require_native_receipt: native,
    }
}

#[test]
fn legacy_recordings() {
    let mut cases = std::collections::BTreeSet::new();
    for line in CASES.lines() {
        let recording: Value = serde_json::from_str(line).unwrap();
        let name = recording["case"].as_str().unwrap();
        cases.insert(name.to_owned());
        if let Some(native) = recording["native"].as_bool() {
            let (status, stdout, stderr) = match collect(&fixture_input(&recording["files"], native)) {
                Ok(output) => (0, String::from_utf8(output.legacy_stdout()).unwrap(), String::new()),
                Err(error) => (1, String::new(), error.legacy_stderr()),
            };
            assert_eq!(recording["status"], status, "{name}");
            assert_eq!(recording["stdout"], stdout, "{name}");
            assert_eq!(recording["stderr"], stderr, "{name}");
        } else {
            let kernel: Vec<&str> = recording["kernel"]
                .as_array()
                .unwrap()
                .iter()
                .map(|row| row.as_str().unwrap())
                .collect();
            let ci: Vec<&str> = recording["ci"]
                .as_array()
                .unwrap()
                .iter()
                .map(|row| row.as_str().unwrap())
                .collect();
            let capture = json_input(&recording["capture"].to_string()).unwrap();
            let journal = json_input(&recording["journal"].to_string()).unwrap();
            match check(&capture, &journal, &kernel, &ci, None) {
                Ok(output) => assert_eq!(recording["result"], serde_json::to_value(output).unwrap(), "{name}"),
                Err(error) => assert_eq!(recording["error"], error.0, "{name}"),
            }
        }
    }
    assert_eq!(cases.len(), 8);
    assert_eq!(CASES.lines().count(), 18);
}

fn positive_files() -> Value {
    CASES
        .lines()
        .map(|line| serde_json::from_str::<Value>(line).unwrap())
        .find(|row| row["status"] == 0)
        .unwrap()["files"]
        .clone()
}

fn document(files: &Value, name: &str) -> Value {
    serde_json::from_str(files[name].as_str().unwrap().trim_start_matches('\u{feff}')).unwrap()
}

fn file(files: &mut Value, name: &str, data: String) {
    files[name] = data.into();
}

fn rejected(files: &Value, reason: &str) {
    let output = collect(&fixture_input(files, false)).unwrap_err();
    assert_eq!(output.0, reason);
    println!("caught {reason}");
}

fn export(files: &mut Value, name: &str, rows: &str) {
    let mut capture = document(files, "capture.json");
    capture[format!("{name}_sha256")] = digest(rows.as_bytes()).into();
    capture[format!("{name}_records")] = rows.lines().count().into();
    file(files, &format!("{name}.xml.txt"), rows.into());
    file(files, "capture.json", capture.to_string());
}

fn native_receipt(files: &mut Value, receipt: &Value) {
    let mut journal = document(files, "journal.json");
    let bytes = receipt.to_string();
    journal["receipt_sha256"] = digest(bytes.as_bytes()).into();
    file(files, "launch-receipt.json", bytes);
    file(files, "journal.json", journal.to_string());
}

fn launch_snapshot(files: &Value) -> Value {
    let journal = document(files, "journal.json");
    let mut receipt = serde_json::json!({
        "root": journal["root"],
        "worker": journal["worker"],
        "source": "Win32_Process snapshot before workload"
    });
    receipt["root"]["session"] = 1.into();
    receipt["worker"]["session"] = 1.into();
    receipt["worker"]["parent"] = 10.into();
    receipt
}

#[test]
fn rejects_metadata_mutants() {
    let files = positive_files();
    for field in ["computer", "boot", "start", "end", "logger"] {
        let mut mutated = files.clone();
        let mut journal = document(&files, "journal.json");
        journal[field] = "different".into();
        file(&mut mutated, "journal.json", journal.to_string());
        rejected(&mutated, &format!("{field} mismatch"));
    }
    for (field, value, reason) in [
        ("kernel_records", 0.into(), "kernel export count mismatch"),
        ("ci_records", 0.into(), "ci export count mismatch"),
        ("events_lost", 1.into(), "incomplete ETL"),
        ("buffers_lost", 1.into(), "incomplete ETL"),
        ("buffers_written", 0.into(), "incomplete ETL"),
        ("size_limited", true.into(), "incomplete ETL"),
        ("etl_sha256", "invalid".into(), "invalid etl_sha256"),
        ("ci_evtx_sha256", "invalid".into(), "invalid ci_evtx_sha256"),
    ] {
        let mut mutated = files.clone();
        let mut capture = document(&files, "capture.json");
        capture[field] = value;
        file(&mut mutated, "capture.json", capture.to_string());
        rejected(&mutated, reason);
    }
    for (field, value, reason) in [
        ("boot", "2026-11-21T15:11:01Z", "invalid launch interval"),
        ("end", "2026-11-21T15:11:00Z", "invalid launch interval"),
        ("start", "2026-11-21T15:11:00", "timestamp lacks UTC offset"),
        ("logger", "other", "unexpected logger"),
    ] {
        let mut mutated = files.clone();
        for name in ["capture.json", "journal.json"] {
            let mut metadata = document(&files, name);
            metadata[field] = value.into();
            file(&mut mutated, name, metadata.to_string());
        }
        rejected(&mutated, reason);
    }
}

#[test]
fn rejects_kernel_and_ci_mutants() {
    let files = positive_files();
    let kernel = files["kernel.xml.txt"].as_str().unwrap();
    let ci = files["ci.xml.txt"].as_str().unwrap();
    let [first, middle, last]: [&str; 3] = ci.lines().collect::<Vec<_>>().try_into().unwrap();
    let duplicate_field = r#"<Data Name="ProcessID">10</Data>"#;
    for (kind, rows, reason) in [
        (
            "kernel",
            kernel.replace("<Computer>host", "<Computer>other"),
            "kernel computer mismatch",
        ),
        ("kernel", kernel.replace(KERNEL, "other"), "kernel provider mismatch"),
        (
            "kernel",
            kernel.replacen(duplicate_field, &duplicate_field.repeat(2), 1),
            "duplicate process field",
        ),
        ("kernel", kernel.repeat(2), "duplicate process birth"),
        (
            "kernel",
            kernel.replace("17.1273702Z", "17.1273703Z"),
            "root birth absent from raw ETL",
        ),
        (
            "kernel",
            kernel.replace("18.1273702Z", "18.1273703Z"),
            "worker birth absent from raw ETL",
        ),
        (
            "kernel",
            kernel.replacen("firefox.exe", "other.exe", 1),
            "root image mismatch",
        ),
        (
            "kernel",
            kernel
                .replace("firefox.exe", "other.exe")
                .replacen("other.exe", "firefox.exe", 1),
            "worker image mismatch",
        ),
        (
            "kernel",
            kernel.replacen("SessionID\">1", "SessionID\">2", 1),
            "root session mismatch",
        ),
        (
            "kernel",
            kernel
                .replace("SessionID\">1", "SessionID\">2")
                .replacen("SessionID\">2", "SessionID\">1", 1),
            "worker session mismatch",
        ),
        (
            "kernel",
            kernel.replace("ParentProcessID\">10", "ParentProcessID\">99"),
            "worker parent mismatch",
        ),
        (
            "kernel",
            kernel.replace("17.1273702Z", "bogus"),
            "unsupported process CreateTime format",
        ),
        (
            "kernel",
            kernel.replace("2026-11-21T15:11:17.1273702Z", "1601-01-01T00:00:00Z"),
            "invalid process CreateTime",
        ),
        (
            "ci",
            ci.replace("<Computer>host", "<Computer>other"),
            "CI computer mismatch",
        ),
        ("ci", ci.replace("/Operational", "/Other"), "CI channel mismatch"),
        (
            "ci",
            ci.replace(
                "Provider Name=\"Microsoft-Windows-CodeIntegrity",
                "Provider Name=\"other",
            ),
            "CI channel mismatch",
        ),
        (
            "ci",
            ci.replace(">101</EventRecordID>", ">oops</EventRecordID>"),
            "invalid CI record ID",
        ),
        ("ci", format!("{first}\n{last}\n{middle}\n"), "invalid CI continuity"),
        (
            "ci",
            format!("{first}\n{middle}\n{middle}\n{last}\n"),
            "invalid CI continuity",
        ),
        ("ci", format!("{first}\n{last}\n"), "CI record gap"),
        ("ci", format!("{first}\n{middle}\n"), "missing CI brackets"),
    ] {
        let mut mutated = files.clone();
        export(&mut mutated, kind, &rows);
        rejected(&mutated, reason);
    }
}

#[test]
fn rejects_native_receipt_mutants() {
    let mut files = positive_files();
    let receipt = launch_snapshot(&files);
    native_receipt(&mut files, &receipt);
    assert!(collect(&fixture_input(&files, true)).is_ok());
    let mut mutant = files.clone();
    file(&mut mutant, "launch-receipt.json", "{}".into());
    rejected(&mutant, "launch receipt digest mismatch");
    mutant["launch-receipt.json"] = Value::Null;
    rejected(&mutant, "missing launch-receipt.json");
    for (role, key, value) in [
        ("", "source", "other".into()),
        ("root", "session", 2.into()),
        ("worker", "session", 2.into()),
        ("worker", "parent", 99.into()),
        ("worker", "pid", 99.into()),
        ("worker", "create_time", "134397474781273703".into()),
        ("worker", "image", "other.exe".into()),
    ] {
        let mut invalid = receipt.clone();
        if role.is_empty() {
            invalid[key] = value;
        } else {
            invalid[role][key] = value;
        }
        native_receipt(&mut files, &invalid);
        rejected(&files, "launch receipt disagrees with journal");
    }
}

fn kernel_event(id: u64, second: u64, fields: &[(&str, &str)]) -> String {
    use std::fmt::Write as _;
    let mut event = format!(
        r#"<Event xmlns="http://schemas.microsoft.com/win/2004/08/events/event"><System><Provider Guid="{KERNEL}"/><EventID>{id}</EventID><Version>2</Version><TimeCreated SystemTime="2026-11-21T15:11:{second:02}Z"/><Computer>host</Computer></System><EventData>"#,
    );
    for (name, value) in fields {
        write!(event, r#"<Data Name="{name}">{value}</Data>"#).unwrap();
    }
    event.push_str("</EventData></Event>\n");
    event
}

#[test]
fn binds_launch_module_and_ci_evidence() {
    let mut files = positive_files();
    native_receipt(&mut files, &launch_snapshot(&positive_files()));
    let mut kernel = files["kernel.xml.txt"].as_str().unwrap().to_owned();
    let worker_line = kernel.lines().last().unwrap().to_owned();
    kernel = kernel.replace(
        &worker_line,
        &worker_line.replace(
            "</EventData>",
            r#"<Data Name="CommandLine">firefox.exe -contentproc gpu</Data></EventData>"#,
        ),
    );
    let mut expected = serde_json::json!({});
    let mut receipts = Vec::new();
    for (name, base) in MODULES.into_iter().zip(["0x10000", "0x20000"]) {
        let path = format!(r"\Device\HarddiskVolume3\Store\{name}");
        let hash = digest(name.as_bytes());
        expected[name] = serde_json::json!({"path": path, "sha256": hash});
        receipts.push(serde_json::json!({
            "name": name, "path": path, "installed_sha256": hash, "size": 1,
            "signature_status": "Valid", "base": base,
        }));
        kernel.push_str(&kernel_event(
            5,
            19,
            &[("ProcessID", "12"), ("ImageBase", base), ("ImageName", &path)],
        ));
    }
    kernel.push_str(&kernel_event(
        2,
        29,
        &[
            ("ProcessID", "12"),
            ("CreateTime", "2026-11-21T15:11:18.1273702Z"),
            ("ImageName", r"\Device\HarddiskVolume3\Browser\firefox.exe"),
            ("ExitTime", "2026-11-21T15:11:29Z"),
            ("ExitCode", "0"),
        ],
    ));
    export(&mut files, "kernel", &kernel);
    let mut capture = document(&files, "capture.json");
    capture["provider_records"] = 5.into();
    file(&mut files, "capture.json", capture.to_string());

    let image = r"\Device\HarddiskVolume3\Browser\firefox.exe";
    let args = super::super::firefox_gpu_activity::Input {
        desktop_before: "",
        desktop_after: "",
        process_before: "",
        process_after: "",
        engines: "",
        capture_run: "",
        root: "10",
        worker: "12",
        role: "gpu",
        start: "2026-11-21T15:11:21Z",
        end: "2026-11-21T15:11:25Z",
        profile: "",
        executable: image,
    };
    let identity = [
        ["2026-11-21T15:11:17.1273702Z", "", "", image].map(str::to_owned),
        ["2026-11-21T15:11:18.1273702Z", "", "", image].map(str::to_owned),
    ];
    let bundle_for = |files: &Value| -> Value {
        let launch = fixture_input(files, true);
        serde_json::to_value(
            browser_etw::collect(browser_etw::Input {
                metadata: launch.capture,
                kernel_etl: launch.kernel_etl,
                ci_evtx: launch.ci_evtx,
                kernel_xml: launch.kernel_xml,
                ci_xml: launch.ci_xml,
                expected: &expected.to_string(),
                root_pid: 10,
                browser_image: image,
                session: 1,
                native: None,
            })
            .unwrap(),
        )
        .unwrap()
    };
    let bundle = bundle_for(&files);
    let pin = serde_json::json!({"source": "trusted-package-pin-v1", "modules": expected.clone()});
    let receipt = serde_json::json!({
        "source": "GetProcessTimes/QueryFullProcessImageName/EnumProcessModulesEx/GetModuleInformation/GetModuleFileNameEx",
        "pid": 12, "create_time": "134397474781273702", "image": image,
        "observed_utc": "2026-11-21T15:11:20Z", "modules": receipts,
    });
    let judge = |files: &Value,
                 bundle: &Value,
                 pin: &Value,
                 receipt: &Value,
                 authentic: bool,
                 args: &super::super::firefox_gpu_activity::Input<'_>| {
        let bytes = receipt.to_string();
        let hash = if authentic {
            digest(bytes.as_bytes())
        } else {
            digest(b"other receipt")
        };
        bind_modules(
            &ModuleEvidence {
                launch: fixture_input(files, false),
                bundle: &bundle.to_string(),
                package_pin: &pin.to_string(),
                module_receipt: &bytes,
                native_payload: None,
                expected_luid: "00000000:000071d9",
            },
            args,
            "1",
            &identity,
            Some(&hash),
        )
    };
    judge(&files, &bundle, &pin, &receipt, true, &args).unwrap();

    let mut no_gpu = files.clone();
    export(
        &mut no_gpu,
        "kernel",
        &kernel.replace("-contentproc gpu", "-contentproc tab"),
    );
    let no_gpu_bundle = bundle_for(&no_gpu);
    assert_eq!(
        judge(&no_gpu, &no_gpu_bundle, &pin, &receipt, true, &args)
            .unwrap_err()
            .0,
        "ambiguous worker module lifetime",
    );

    let mut duplicates = files.clone();
    let load = kernel.lines().find(|line| line.contains(MODULES[0])).unwrap();
    export(&mut duplicates, "kernel", &format!("{kernel}{load}\n"));
    let mut metadata = document(&duplicates, "capture.json");
    metadata["provider_records"] = 6.into();
    file(&mut duplicates, "capture.json", metadata.to_string());
    let duplicate_bundle = bundle_for(&duplicates);
    assert_eq!(
        judge(&duplicates, &duplicate_bundle, &pin, &receipt, true, &args)
            .unwrap_err()
            .0,
        format!("{} mapped path missing or ambiguous", MODULES[0]),
    );

    let mut without_payload = files.clone();
    let mut metadata = document(&files, "capture.json");
    metadata["native_payload_sha256"] = digest(b"retained native bytes").into();
    file(&mut without_payload, "capture.json", metadata.to_string());
    assert_eq!(
        judge(&without_payload, &bundle, &pin, &receipt, true, &args)
            .unwrap_err()
            .0,
        "missing native-payload.jsonl"
    );

    let reject = |result: Result<()>, reason: &str| {
        assert_eq!(result.unwrap_err().0, reason);
        println!("caught {reason}");
    };
    for key in [
        "computer",
        "boot",
        "boot_id",
        "start",
        "end",
        "processes",
        "loads",
        "unloads",
        "process_exits",
        "unattributed_kernel_records",
        "capture",
        "ci_export",
        "expected",
    ] {
        let mut mutated = bundle.clone();
        mutated[key] = "substitute".into();
        let reason = match key {
            "capture" | "ci_export" | "expected" => {
                "normalized module metadata or pins disagree with verified trace".into()
            }
            _ => format!("normalized module {key} disagrees with verified trace"),
        };
        reject(judge(&files, &mutated, &pin, &receipt, true, &args), &reason);
    }
    let mut mutated = pin.clone();
    mutated["source"] = "untrusted".into();
    reject(
        judge(&files, &bundle, &mutated, &receipt, true, &args),
        "invalid external package pin",
    );
    for (key, value) in [("path", "other.dll"), ("sha256", "malformed")] {
        let mut mutated = pin.clone();
        mutated["modules"][MODULES[0]][key] = value.into();
        reject(
            judge(&files, &bundle, &mutated, &receipt, true, &args),
            "invalid package module pin",
        );
    }
    reject(
        judge(&files, &bundle, &pin, &receipt, false, &args),
        "independent module receipt digest mismatch",
    );
    for (key, value) in [
        ("source", "other".into()),
        ("pid", 99.into()),
        ("create_time", "134397474781273712".into()),
        ("image", "other.exe".into()),
        ("observed_utc", "2026-11-21T15:11:22Z".into()),
    ] {
        let mut mutated = receipt.clone();
        mutated[key] = value;
        reject(
            judge(&files, &bundle, &pin, &mutated, true, &args),
            "independent worker process identity mismatch",
        );
    }
    let mut mutated = receipt.clone();
    mutated["modules"][1] = mutated["modules"][0].clone();
    reject(
        judge(&files, &bundle, &pin, &mutated, true, &args),
        "independent module observation incomplete or ambiguous",
    );
    let mut mutated = receipt.clone();
    mutated["image"] = r"\Device\Other\firefox.exe".into();
    reject(
        judge(&files, &bundle, &pin, &mutated, true, &args),
        "independent worker birth or image mismatch",
    );
    for (key, value) in [
        ("path", "other.dll".into()),
        ("base", "invalid".into()),
        ("size", 0.into()),
        ("signature_status", "Invalid".into()),
        ("installed_sha256", digest(b"other").into()),
    ] {
        let mut mutated = receipt.clone();
        mutated["modules"][0][key] = value;
        reject(
            judge(&files, &bundle, &pin, &mutated, true, &args),
            &format!("{} independent installed-file identity mismatch", MODULES[0]),
        );
    }
    let mut mutated = receipt.clone();
    mutated["modules"][0]["base"] = "0x30000".into();
    reject(
        judge(&files, &bundle, &pin, &mutated, true, &args),
        &format!("{} mapped load missing or ambiguous", MODULES[0]),
    );
    let mut mutated = receipt.clone();
    mutated["observed_utc"] = "2026-11-21T15:11:18Z".into();
    reject(
        judge(&files, &bundle, &pin, &mutated, true, &args),
        &format!("{} mapped load missing or ambiguous", MODULES[0]),
    );
    let mut wrong = args;
    wrong.worker = "99";
    reject(
        judge(&files, &bundle, &pin, &receipt, true, &wrong),
        "launch worker identity mismatch",
    );
    wrong.worker = "12";
    wrong.end = "2026-11-21T15:11:30Z";
    reject(
        judge(&files, &bundle, &pin, &receipt, true, &wrong),
        "worker module birth or interval mismatch",
    );
    wrong.end = "2026-11-21T15:11:31Z";
    reject(
        judge(&files, &bundle, &pin, &receipt, true, &wrong),
        "module logger, boot or workload window mismatch",
    );
}

#[test]
fn legacy_strict_activity_recordings() {
    use super::super::firefox_gpu_activity;
    use std::fmt::Write as _;
    let cases = include_str!("../../../../tests/fixtures/collectors/firefox_launch_boundary/strict.jsonl");
    for line in cases.lines() {
        let row: Value = serde_json::from_str(line).unwrap();
        let name = row["case"].as_str().unwrap();
        use serde::Deserialize as _;
        let activity: firefox_gpu_activity::Input<'_> = firefox_gpu_activity::Input::deserialize(&row["args"]).unwrap();
        let mut files = row["trace"].clone();
        files["journal.json"] = files["launch.json"].clone();
        let arg = |key| row["args"][key].as_str().unwrap();
        let evidence = ModuleEvidence {
            launch: fixture_input(&files, false),
            bundle: arg("module_bundle"),
            package_pin: arg("package_pin"),
            module_receipt: arg("module_receipt"),
            native_payload: None,
            expected_luid: arg("expected_luid"),
        };
        let (status, stdout, stderr) = match firefox_gpu_activity::collect_strict(&activity, &evidence) {
            Ok(activities) => {
                let mut stdout = String::new();
                for result in activities {
                    writeln!(
                        stdout,
                        "pid={} role={} luid={} pci={} dxgi_software={} samples={} description={}",
                        activity.worker,
                        activity.role,
                        result.luid,
                        result.pci,
                        u8::from(result.software),
                        result.samples,
                        result.description
                    )
                    .unwrap();
                }
                stdout.push_str("evidence=process_engine_activity\n");
                (0, stdout, String::new())
            }
            Err(error) => (1, String::new(), InvalidEvidence(error).legacy_stderr()),
        };
        assert_eq!(row["stderr"], stderr, "{name}");
        assert_eq!(row["status"], status, "{name}");
        assert_eq!(row["stdout"], stdout, "{name}");
    }
    assert_eq!(cases.lines().count(), 16);
}

#[test]
fn rejects_software_even_when_it_is_the_expected_luid() {
    use super::super::firefox_gpu_activity;
    use serde::Deserialize as _;
    let cases = include_str!("../../../../tests/fixtures/collectors/firefox_launch_boundary/strict.jsonl");
    let row = cases
        .lines()
        .map(|line| serde_json::from_str::<Value>(line).unwrap())
        .find(|row| row["case"] == "test_cli_rejects_fallback_and_wrong_adapter")
        .unwrap();
    let mut files = row["trace"].clone();
    files["journal.json"] = files["launch.json"].clone();
    let activity = firefox_gpu_activity::Input::deserialize(&row["args"]).unwrap();
    let arg = |key| row["args"][key].as_str().unwrap();
    let evidence = ModuleEvidence {
        launch: fixture_input(&files, false),
        bundle: arg("module_bundle"),
        package_pin: arg("package_pin"),
        module_receipt: arg("module_receipt"),
        native_payload: None,
        expected_luid: "00000000:000070e6",
    };
    assert_eq!(
        firefox_gpu_activity::collect_strict(&activity, &evidence).unwrap_err(),
        "wrong or software adapter"
    );
    println!("caught wrong or software adapter");
}
