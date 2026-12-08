//! Strict Firefox acquisition and dispatch, behind the managed runner boundary.

use super::{
    browser_etw::{self, NativeReplay},
    ci_bookmark::{Bookmark, WAIT},
    firefox_gpu_activity::{self, Activity},
    firefox_launch_boundary::{self, ModuleEvidence},
};
use crate::{runner_client::Refusal, runner_session::ErrorCode};
use serde::Deserialize;
use serde_json::{Value, json};
use std::time::Instant;

const UMD: &str = "osvgpu-wddm-umd.dll";
const COMPILER: &str = "osvgpu-shader-compiler.dll";

#[derive(Clone, Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct BrowserPin {
    pub path: String,
    pub sha256: String,
}

#[derive(Debug)]
pub enum Failure {
    Infra(String),
    Invalid(String),
    Fail(String),
}

pub type Result<T> = std::result::Result<T, Failure>;

pub struct Binding<'a> {
    pub boot_id: &'a str,
    pub luid: &'a str,
    pub umd_path: &'a str,
    pub umd_sha256: &'a str,
    pub driver_store: &'a str,
    pub artifact_members: &'a std::collections::BTreeMap<String, String>,
    pub catalog_signer: &'a str,
}

pub struct Image {
    pub nt_path: String,
    pub installed_sha256: String,
    pub signer: String,
    pub catalog_member: bool,
}

pub struct Launch {
    pub path: String,
    pub nt_path: String,
    pub installed_sha256: String,
    /// The managed runner verified Authenticode and the legacy Mozilla identity.
    pub mozilla_signature_valid: bool,
}

pub struct Exports {
    pub metadata: String,
    pub kernel_etl: Vec<u8>,
    pub ci_evtx: Vec<u8>,
    pub kernel_xml: Vec<u8>,
    pub ci_xml: Vec<u8>,
    pub native_payload: Option<Vec<u8>>,
    pub activity: Value,
}

/// The managed implementation seals each acquisition in the job evidence directory as it
/// completes. In particular finalized ETL and both receipts survive a CI timeout. Methods
/// run under one absolute manifest deadline and one leased runner boot.
/// The launch and receipt methods use the managed console operations of DESIGN §9.4.9.
pub trait Runner {
    fn start_kernel_process_trace(&mut self, deadline: Instant) -> Result<()>;
    fn ci_before(&mut self, deadline: Instant) -> Result<Bookmark>;
    fn launch(&mut self, pin: &BrowserPin, deadline: Instant) -> Result<Launch>;
    fn process_receipt(&mut self, deadline: Instant) -> Result<String>;
    fn module_receipt(&mut self, deadline: Instant) -> Result<String>;
    fn inspect_installed_member(&mut self, path: &str, deadline: Instant) -> Result<Image>;
    fn invoke_and_wait_for_exit(&mut self, deadline: Instant) -> Result<()>;
    fn finalize_trace(&mut self, deadline: Instant) -> Result<String>;
    fn ci_after(&mut self, before: &Bookmark, end: &str, deadline: Instant) -> std::result::Result<Bookmark, Refusal>;
    fn export_and_render(&mut self, before: &Bookmark, after: &Bookmark, deadline: Instant) -> Result<Exports>;
    fn retain_launch_journal(&mut self, journal: &str) -> Result<()>;
    fn retain_normalized_trace(&mut self, normalized: &[u8]) -> Result<()>;
}

pub(crate) fn valid_digest(digest: &str) -> bool {
    digest.len() == 64 && digest.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

// SHA-256 of the DER leaf selected by build/recipe-1.txt (windrivers2/keys/osvgpu-test-leaf.pem).
#[cfg(unix)]
pub(crate) const TEST_CATALOG_SIGNER: &str = "5f6cfb5501d4dbaa7cf92d78fa122d8204f1635e59f199c8139148423ab97aa6";

#[cfg(unix)]
pub(crate) fn acceptable_catalog_member(reply: &Value) -> bool {
    // The test key is public. This exception is only for qualification of the
    // exact package catalog and member bytes already bound to the managed run.
    reply["trusted_member"] == true
        || (reply["trusted_member"] == false
            && reply["signer_sha256"] == TEST_CATALOG_SIGNER
            // CERT_E_UNTRUSTEDROOT or CERT_E_UNTRUSTEDTESTROOT.
            && matches!(reply["trust_status"].as_u64(), Some(0x800B_0109 | 0x800B_010D)))
}

fn invalid(reason: impl Into<String>) -> Failure {
    Failure::Invalid(reason.into())
}

fn infra(reason: impl Into<String>) -> Failure {
    Failure::Infra(reason.into())
}

fn parse(text: &str) -> Result<Value> {
    serde_json::from_str(text).map_err(|error| invalid(error.to_string()))
}

fn browser_pin(base: &Value) -> Result<BrowserPin> {
    let entry = base
        .pointer("/components/browsers/firefox")
        .ok_or_else(|| infra("missing verified Firefox base pin"))?;
    let pin: BrowserPin = serde_json::from_value(entry.clone()).map_err(|_| invalid("invalid Firefox base pin"))?;
    if pin.path.is_empty() || !valid_digest(&pin.sha256) {
        return Err(invalid("invalid Firefox base pin"));
    }
    Ok(pin)
}

fn package_pins(runner: &mut impl Runner, binding: &Binding<'_>, deadline: Instant) -> Result<Value> {
    let compiler_digest = binding
        .artifact_members
        .get(COMPILER)
        .ok_or_else(|| infra("missing compiler artifact member"))?;
    if binding.driver_store.is_empty() || binding.catalog_signer.is_empty() {
        return Err(infra("missing bound DriverStore or artifact catalog signer"));
    }
    let compiler_path = format!("{}\\{COMPILER}", binding.driver_store.trim_end_matches('\\'));
    let mut pins = json!({});
    for (name, path, digest) in [
        (UMD, binding.umd_path, binding.umd_sha256),
        (COMPILER, compiler_path.as_str(), compiler_digest.as_str()),
    ] {
        let observed = runner.inspect_installed_member(path, deadline)?;
        if !valid_digest(digest)
            || observed.installed_sha256 != digest
            || observed.signer != binding.catalog_signer
            || !observed.catalog_member
        {
            return Err(invalid(format!("{name} installed file disagrees with bound artifact")));
        }
        pins[name] = json!({"path":observed.nt_path,"sha256":digest});
    }
    Ok(pins)
}

pub fn dispatch(
    runner: &mut impl Runner,
    verified_base: &Value,
    binding: &Binding<'_>,
    deadline: Instant,
) -> Result<Vec<Activity>> {
    let prepared = prepare(runner, verified_base, binding, deadline)?;
    let launch = prepared.launch();
    firefox_launch_boundary::collect(&launch).map_err(|error| invalid(error.0))?;
    collect_activity(
        launch,
        &prepared.activity,
        &prepared.normalized,
        &prepared.package_pin,
        &prepared.module,
        prepared.exports.native_payload.as_deref(),
        &prepared.context,
    )
}

pub(super) struct Prepared {
    exports: Exports,
    journal: String,
    process: String,
    module: String,
    normalized: Vec<u8>,
    pub package_pin: String,
    activity: String,
    pub context: StrictContext,
}

impl Prepared {
    fn launch(&self) -> firefox_launch_boundary::Input<'_> {
        firefox_launch_boundary::Input {
            capture: &self.exports.metadata,
            journal: &self.journal,
            kernel_etl: &self.exports.kernel_etl,
            ci_evtx: &self.exports.ci_evtx,
            kernel_xml: &self.exports.kernel_xml,
            ci_xml: &self.exports.ci_xml,
            receipt: Some(&self.process),
            require_native_receipt: true,
        }
    }
}

pub(crate) struct StrictContext {
    executable: String,
    luid: String,
}

pub(super) fn prepare(
    runner: &mut impl Runner,
    verified_base: &Value,
    binding: &Binding<'_>,
    deadline: Instant,
) -> Result<Prepared> {
    let pin = browser_pin(verified_base)?;
    let before = runner.ci_before(deadline)?;
    if !before.valid() || before.boot_id != binding.boot_id {
        return Err(invalid("starting CI bookmark disagrees with runner boot"));
    }
    runner.start_kernel_process_trace(deadline)?;
    let launch = runner.launch(&pin, deadline)?;
    if !launch.path.eq_ignore_ascii_case(&pin.path)
        || launch.installed_sha256 != pin.sha256
        || !launch.mozilla_signature_valid
    {
        return Err(invalid("launched Firefox disagrees with verified base pin"));
    }
    let process = runner.process_receipt(deadline)?;
    let module = runner.module_receipt(deadline)?;
    let observed = parse(&process)?;
    for role in ["root", "worker"] {
        if !observed[role]["image"]
            .as_str()
            .is_some_and(|path| path.eq_ignore_ascii_case(&launch.nt_path))
        {
            return Err(invalid("observed Firefox image disagrees with verified launch"));
        }
    }
    let pins = package_pins(runner, binding, deadline)?;
    runner.invoke_and_wait_for_exit(deadline)?;
    let end = runner.finalize_trace(deadline)?;
    let after = runner
        .ci_after(&before, &end, deadline.min(Instant::now() + WAIT))
        .map_err(|error| match error.code {
            ErrorCode::DigestMismatch | ErrorCode::ProtocolMismatch => invalid(error.message),
            _ => infra(error.message),
        })?;
    if !after.covers(&before, &end) {
        return Err(invalid("ending CI bookmark disagrees with capture bracket"));
    }
    let exports = runner.export_and_render(&before, &after, deadline)?;
    let metadata = parse(&exports.metadata)?;
    if metadata["end"] != end || metadata["boot_id"] != binding.boot_id {
        return Err(invalid("trace disagrees with finalized capture identity"));
    }
    if metadata["events_lost"] != 0
        || metadata["buffers_lost"] != 0
        || metadata["buffers_written"].as_u64().unwrap_or_default() == 0
        || metadata["size_limited"] != false
    {
        return Err(infra("ETL lost data or completeness is unknown"));
    }
    let journal = json!({
        "computer": metadata["computer"], "boot": metadata["boot"],
        "start": metadata["start"], "end": metadata["end"], "logger": metadata["logger"],
        "session": observed["root"]["session"],
        "root": observed["root"], "worker": observed["worker"],
        "ci_before": before, "ci_after": after,
        "receipt_sha256": browser_etw::digest(process.as_bytes()),
    })
    .to_string();
    let launch = firefox_launch_boundary::Input {
        capture: &exports.metadata,
        journal: &journal,
        kernel_etl: &exports.kernel_etl,
        ci_evtx: &exports.ci_evtx,
        kernel_xml: &exports.kernel_xml,
        ci_xml: &exports.ci_xml,
        receipt: Some(&process),
        require_native_receipt: true,
    };
    runner.retain_launch_journal(&journal)?;
    let root = observed["root"]["pid"]
        .as_u64()
        .ok_or_else(|| invalid("missing root PID"))?;
    let session = observed["root"]["session"]
        .as_u64()
        .ok_or_else(|| invalid("missing console session"))?;
    let native = match (metadata.get("native_payload_sha256"), exports.native_payload.as_deref()) {
        (None, None) => None,
        (Some(hash), Some(records)) => Some(NativeReplay::Payload {
            records,
            sha256: hash.as_str().ok_or_else(|| invalid("invalid declared TDH digest"))?,
        }),
        (Some(_), None) => return Err(infra("missing declared TDH payload")),
        (None, Some(_)) => return Err(invalid("undeclared TDH payload")),
    };
    let normalized = browser_etw::collect(browser_etw::Input {
        metadata: launch.capture,
        kernel_etl: launch.kernel_etl,
        ci_evtx: launch.ci_evtx,
        kernel_xml: launch.kernel_xml,
        ci_xml: launch.ci_xml,
        expected: &pins.to_string(),
        root_pid: root,
        browser_image: observed["root"]["image"].as_str().unwrap(),
        session,
        native,
    })
    .map_err(|error| invalid(error.0))?
    .legacy_bytes();
    runner.retain_normalized_trace(&normalized)?;
    let package_pin = json!({"source":"trusted-package-pin-v1","modules":pins}).to_string();
    let activity = exports.activity.to_string();
    Ok(Prepared {
        exports,
        journal,
        process,
        module,
        normalized,
        package_pin,
        activity,
        context: StrictContext {
            executable: pin.path,
            luid: binding.luid.into(),
        },
    })
}

pub(crate) fn collect_activity(
    launch: firefox_launch_boundary::Input<'_>,
    activity: &str,
    normalized: &[u8],
    package_pin: &str,
    module: &str,
    native_payload: Option<&[u8]>,
    context: &StrictContext,
) -> Result<Vec<Activity>> {
    let value = parse(activity)?;
    let activity = firefox_gpu_activity::Input::deserialize(&value).map_err(|error| infra(error.to_string()))?;
    if !activity.executable.eq_ignore_ascii_case(&context.executable) {
        return Err(invalid("activity executable disagrees with verified base pin"));
    }
    firefox_gpu_activity::collect_strict(
        &activity,
        &ModuleEvidence {
            launch,
            bundle: std::str::from_utf8(normalized).map_err(|error| invalid(error.to_string()))?,
            package_pin,
            module_receipt: module,
            native_payload,
            expected_luid: &context.luid,
        },
    )
    .map_err(|reason| match reason.as_str() {
        "module collection incomplete" => infra(reason),
        "wrong adapter or fallback engine activity" | "wrong or software adapter" => Failure::Fail(reason),
        _ => invalid(reason),
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeMap;
    use std::time::Duration;

    const BROWSER_DIGEST: &str = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    const DRIVER_DIGEST: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    const STORE: &str = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu-wddm.inf_amd64_fixture";
    const UMD_PATH: &str = r"C:\Windows\System32\osvgpu-wddm-umd.dll";

    struct Replay {
        trace: Value,
        activity: Value,
        events: Vec<&'static str>,
        mutation: &'static str,
    }

    impl Replay {
        fn file(&self, name: &str) -> String {
            self.trace[name].as_str().unwrap().into()
        }

        fn bookmark(&self, key: &str) -> Bookmark {
            let journal: Value = serde_json::from_str(&self.file("launch.json")).unwrap();
            let mut bookmark = journal[key].clone();
            bookmark["boot_id"] = json!("boot");
            serde_json::from_value(bookmark).unwrap()
        }
    }

    impl Runner for Replay {
        fn start_kernel_process_trace(&mut self, _: Instant) -> Result<()> {
            self.events.push("trace-start");
            Ok(())
        }

        fn ci_before(&mut self, _: Instant) -> Result<Bookmark> {
            self.events.push("ci-before");
            let mut mark = self.bookmark("ci_before");
            if self.mutation == "boot" {
                mark.boot_id = "other".into();
            }
            Ok(mark)
        }

        fn launch(&mut self, pin: &BrowserPin, _: Instant) -> Result<Launch> {
            self.events.push("launch");
            assert_eq!(pin.path, r"C:\test\firefox.exe");
            assert_eq!(pin.sha256, BROWSER_DIGEST);
            Ok(Launch {
                path: pin.path.clone(),
                nt_path: r"\Device\HarddiskVolume3\Browser\firefox.exe".into(),
                installed_sha256: if self.mutation == "browser-replaced" {
                    DRIVER_DIGEST
                } else {
                    BROWSER_DIGEST
                }
                .into(),
                mozilla_signature_valid: self.mutation != "browser-signature",
            })
        }

        fn process_receipt(&mut self, _: Instant) -> Result<String> {
            self.events.push("process-receipt");
            let receipt = self.file("launch-receipt.json");
            Ok(if self.mutation == "reused-birth" {
                receipt.replace("134395910410000000", "134395910420000000")
            } else {
                receipt
            })
        }

        fn module_receipt(&mut self, _: Instant) -> Result<String> {
            self.events.push("module-receipt");
            let receipt = self.activity["module_receipt"].as_str().unwrap();
            Ok(if self.mutation == "module-replaced" {
                receipt.replace(DRIVER_DIGEST, BROWSER_DIGEST)
            } else {
                receipt.into()
            })
        }

        fn inspect_installed_member(&mut self, path: &str, _: Instant) -> Result<Image> {
            self.events.push("inspect-member");
            let basename = path.rsplit('\\').next().unwrap();
            assert!(path == UMD_PATH || path == format!("{STORE}\\{COMPILER}"));
            Ok(Image {
                nt_path: format!(r"\Device\HarddiskVolume3\Driver\{basename}"),
                installed_sha256: if self.mutation == "artifact" {
                    BROWSER_DIGEST
                } else {
                    DRIVER_DIGEST
                }
                .into(),
                signer: if self.mutation == "signer" {
                    "other"
                } else {
                    "catalog signer"
                }
                .into(),
                catalog_member: self.mutation != "catalog-membership",
            })
        }

        fn invoke_and_wait_for_exit(&mut self, _: Instant) -> Result<()> {
            self.events.push("workload-and-exit");
            Ok(())
        }

        fn finalize_trace(&mut self, _: Instant) -> Result<String> {
            self.events.push("trace-finalized");
            Ok(self.bookmark("ci_after").utc)
        }

        fn ci_after(
            &mut self,
            before: &Bookmark,
            end: &str,
            deadline: Instant,
        ) -> std::result::Result<Bookmark, Refusal> {
            self.events.push("ci-after");
            assert_eq!(*before, self.bookmark("ci_before"));
            assert_eq!(end, self.bookmark("ci_after").utc);
            assert!(deadline <= Instant::now() + WAIT);
            match self.mutation {
                "timeout" => Err(Refusal {
                    code: ErrorCode::Timeout,
                    message: "ending CI bookmark deadline expired".into(),
                    detail: Value::Null,
                }),
                "stale" => Ok(before.clone()),
                _ => Ok(self.bookmark("ci_after")),
            }
        }

        fn export_and_render(&mut self, before: &Bookmark, after: &Bookmark, _: Instant) -> Result<Exports> {
            self.events.push("export-and-render");
            assert_eq!((before.record, after.record), (100, 101));
            let mut metadata: Value = serde_json::from_str(&self.file("capture.json")).unwrap();
            metadata["boot_id"] = json!("boot");
            match self.mutation {
                "loss" => metadata["events_lost"] = json!(1),
                "count" => metadata["ci_records"] = json!(1),
                "tdh-missing" => metadata["native_payload_sha256"] = json!(BROWSER_DIGEST),
                _ => (),
            }
            let bytes = |name| {
                if self.mutation == name {
                    b"substituted".to_vec()
                } else {
                    self.file(name).into_bytes()
                }
            };
            Ok(Exports {
                metadata: metadata.to_string(),
                kernel_etl: bytes("kernel.etl"),
                ci_evtx: bytes("ci.evtx"),
                kernel_xml: bytes("kernel.xml.txt"),
                ci_xml: bytes("ci.xml.txt"),
                native_payload: (self.mutation == "tdh-undeclared").then(Vec::new),
                activity: self.activity.clone(),
            })
        }

        fn retain_launch_journal(&mut self, _: &str) -> Result<()> {
            self.events.push("launch-journal");
            Ok(())
        }

        fn retain_normalized_trace(&mut self, _: &[u8]) -> Result<()> {
            self.events.push("normalized");
            Ok(())
        }
    }

    fn replay(case: &str, mutation: &'static str) -> Replay {
        let cases = include_str!("../../../../tests/fixtures/collectors/firefox_launch_boundary/strict.jsonl");
        let row: Value = cases
            .lines()
            .map(|line| serde_json::from_str::<Value>(line).unwrap())
            .find(|row| row["case"] == case)
            .unwrap();
        Replay {
            trace: row["trace"].clone(),
            activity: row["args"].clone(),
            events: Vec::new(),
            mutation,
        }
    }

    fn run(replay: &mut Replay, base: &Value, luid: &str) -> Result<Vec<Activity>> {
        dispatch(
            replay,
            base,
            &Binding {
                boot_id: "boot",
                luid,
                umd_path: UMD_PATH,
                umd_sha256: DRIVER_DIGEST,
                driver_store: STORE,
                artifact_members: &BTreeMap::from([(COMPILER.into(), DRIVER_DIGEST.into())]),
                catalog_signer: "catalog signer",
            },
            Instant::now() + Duration::from_secs(120),
        )
    }

    #[test]
    fn strict_dispatch_reuses_collectors_and_consumes_pt29_pin() {
        let base: Value =
            serde_json::from_str(include_str!("../../../../tests/fixtures/strict_firefox/base.json")).unwrap();
        let case = "test_cli_joins_hardware_worker_and_mapped_modules";
        let mut positive = replay(case, "");
        let luid = positive.activity["expected_luid"].as_str().unwrap().to_owned();
        assert_eq!(run(&mut positive, &base, &luid).unwrap()[0].luid, luid);
        assert_eq!(
            positive.events,
            [
                "ci-before",
                "trace-start",
                "launch",
                "process-receipt",
                "module-receipt",
                "inspect-member",
                "inspect-member",
                "workload-and-exit",
                "trace-finalized",
                "ci-after",
                "export-and-render",
                "launch-journal",
                "normalized",
            ]
        );

        for mutation in [
            "boot",
            "reused-birth",
            "browser-replaced",
            "browser-signature",
            "module-replaced",
            "signer",
            "artifact",
            "catalog-membership",
            "stale",
            "kernel.etl",
            "ci.evtx",
            "kernel.xml.txt",
            "ci.xml.txt",
            "tdh-undeclared",
            "count",
        ] {
            let result = run(&mut replay(case, mutation), &base, &luid);
            assert!(matches!(result, Err(Failure::Invalid(_))), "{mutation}: {result:?}");
        }
        assert!(matches!(
            run(&mut replay(case, "loss"), &base, &luid),
            Err(Failure::Infra(_))
        ));
        let mut software = replay(case, "");
        for key in ["desktop_before", "desktop_after"] {
            software.activity[key] = software.activity[key]
                .as_str()
                .unwrap()
                .replace(
                    "flags=0x00000000 description=\"OSVGPU\"",
                    "flags=0x00000002 description=\"OSVGPU\"",
                )
                .into();
        }
        assert!(matches!(run(&mut software, &base, &luid), Err(Failure::Fail(_))));
        let mut timeout = replay(case, "timeout");
        assert!(matches!(run(&mut timeout, &base, &luid), Err(Failure::Infra(_))));
        assert!(timeout.events.ends_with(&["trace-finalized", "ci-after"]));
        assert!(matches!(
            run(&mut replay(case, "tdh-missing"), &base, &luid),
            Err(Failure::Infra(_))
        ));
        let mut missing = replay(case, "");
        assert!(matches!(run(&mut missing, &json!({}), &luid), Err(Failure::Infra(_))));
        assert!(missing.events.is_empty());
    }
}
