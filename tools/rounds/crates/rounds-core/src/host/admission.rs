use super::{Commands, SLOTS, output};
use serde_json::{Value, json};
use std::fs;
use std::io;
use std::path::Path;

const SLICE: &str = "/machine.slice/machine-vgpuwork.slice";
pub(super) const PARTITION: &str = "/machine/vgpuwork";

const CGROUP_ROOT: &str = "/sys/fs/cgroup";

#[derive(Clone, Copy)]
struct Limits {
    quota: u64,
    period: u64,
    high: u64,
    max: u64,
}

fn effective_limits(commands: &mut impl Commands, cgroup: &Path) -> io::Result<Limits> {
    let slice = output(
        commands,
        &[
            "systemctl",
            "show",
            "machine-vgpuwork.slice",
            "-p",
            "ActiveState",
            "-p",
            "ControlGroup",
        ],
    )?;
    if !slice.lines().any(|line| line == "ActiveState=active")
        || !slice
            .lines()
            .any(|line| line.strip_prefix("ControlGroup=") == Some(SLICE))
    {
        return Err(super::lifecycle::refuse(
            "systemd aggregate slice inactive or mismatched",
        ));
    }
    let dir = cgroup.join(SLICE.trim_start_matches('/'));
    let parse = |value: &str| -> io::Result<u64> {
        if value == "max" {
            return Err(super::lifecycle::refuse(
                "effective Edi limits exceed half of the machine",
            ));
        }
        value.parse().map_err(io::Error::other)
    };
    let cpu = fs::read_to_string(dir.join("cpu.max"))?;
    let fields: Vec<_> = cpu.split_whitespace().collect();
    let [quota, period] = fields[..] else {
        return Err(io::Error::other("invalid cpu.max"));
    };
    Ok(Limits {
        quota: parse(quota)?,
        period: parse(period)?,
        high: parse(fs::read_to_string(dir.join("memory.high"))?.trim())?,
        max: parse(fs::read_to_string(dir.join("memory.max"))?.trim())?,
    })
}

fn mem_kib(mem: &str, name: &str) -> io::Result<u64> {
    mem.lines()
        .find_map(|line| line.strip_prefix(name))
        .and_then(|line| line.split_whitespace().next())
        .and_then(|value| value.parse().ok())
        .ok_or_else(|| io::Error::other(format!("missing or invalid {name} in meminfo")))
}

fn validate_limits(limits: Limits, cpu_count: u64, total_bytes: u64) -> io::Result<()> {
    let Limits {
        quota,
        period,
        high,
        max,
    } = limits;
    if quota == 0
        || period == 0
        || quota.saturating_mul(2) > cpu_count.saturating_mul(period)
        || max == 0
        || max > total_bytes / 2
        || high == 0
        || high > max
        || high.saturating_mul(100) > total_bytes.saturating_mul(45)
    {
        return Err(super::lifecycle::refuse(
            "effective Edi limits exceed half of the machine",
        ));
    }
    Ok(())
}

// The full object has already been validated. Deserialize one member at a time
// to locate its value without changing the original spelling or whitespace.
fn admission_bytes(source: &str, admission: &Value) -> io::Result<Vec<u8>> {
    let members = &source.trim_start()[1..];
    let mut remaining = members.trim_start();
    let mut value_range = None;
    while !remaining.starts_with('}') {
        let mut key = serde_json::Deserializer::from_str(remaining).into_iter::<String>();
        let name = key.next().transpose()?.expect("validated config key");
        let value = remaining[key.byte_offset()..].trim_start()[1..].trim_start();
        let mut entry = serde_json::Deserializer::from_str(value).into_iter::<serde::de::IgnoredAny>();
        entry.next().transpose()?.expect("validated config value");
        if name == "admission" {
            let start = source.len() - value.len();
            value_range = Some(start..start + entry.byte_offset());
        }
        remaining = value[entry.byte_offset()..].trim_start();
        if let Some(next) = remaining.strip_prefix(',') {
            remaining = next.trim_start();
        }
    }

    let encoded = serde_json::to_string(admission)?;
    let bytes = match value_range {
        Some(range) => format!("{}{encoded}{}", &source[..range.start], &source[range.end..]),
        None => {
            let start = source.len() - members.len();
            let comma = if members.trim_start().starts_with('}') { "" } else { "," };
            format!(r#"{}"admission":{encoded}{comma}{members}"#, &source[..start])
        }
    };
    Ok(bytes.into_bytes())
}

/// Record the effective slice limits in the existing host configuration.
pub fn adopt(
    commands: &mut impl Commands,
    root: &Path,
    thresholds: [Option<u64>; 2],
    cancelled: &impl Fn() -> bool,
) -> io::Result<Value> {
    adopt_at(commands, root, Path::new(CGROUP_ROOT), thresholds, cancelled, || {
        let mem = fs::read_to_string("/proc/meminfo")?;
        Ok((
            std::thread::available_parallelism()?.get() as u64,
            mem_kib(&mem, "MemTotal:")?.saturating_mul(1024),
        ))
    })
}

fn adopt_at(
    commands: &mut impl Commands,
    root: &Path,
    cgroup: &Path,
    [min_disk_gib, min_gpu_mib]: [Option<u64>; 2],
    cancelled: &impl Fn() -> bool,
    machine_size: impl FnOnce() -> io::Result<(u64, u64)>,
) -> io::Result<Value> {
    let path = root.join("config.json");
    if !path.try_exists()? {
        return Err(super::lifecycle::refuse("host config.json is absent"));
    }
    let _ledger = super::lifecycle::lock(&root.join("ledger.lock"), std::time::Duration::from_secs(30), cancelled)?;
    let source = fs::read_to_string(&path)?;
    let config: Value = serde_json::from_str(&source)?;
    let config = config
        .as_object()
        .ok_or_else(|| io::Error::other("expected host config object"))?;
    let threshold = |value: Option<u64>, key: &str| {
        value.or_else(|| config.get("admission")?[key].as_u64()).ok_or_else(|| {
            super::lifecycle::refuse(format!(
                "missing admission threshold; supply --{}",
                key.replace('_', "-")
            ))
        })
    };
    let limits = effective_limits(commands, cgroup)?;
    let (cpus, bytes) = machine_size()?;
    validate_limits(limits, cpus, bytes)?;
    let admission = json!({
        "cpu_quota": limits.quota, "cpu_period": limits.period,
        "memory_high": limits.high, "memory_max": limits.max,
        "min_disk_gib": threshold(min_disk_gib, "min_disk_gib")?,
        "min_gpu_mib": threshold(min_gpu_mib, "min_gpu_mib")?,
    });
    let unchanged = config.get("admission") == Some(&admission);
    if !unchanged {
        let bytes = admission_bytes(&source, &admission)?;
        super::lifecycle::check_cancel(cancelled)?;
        crate::state::write_atomic(&path, &bytes)?;
    }
    Ok(admission)
}

/// The caller holds ledger.lock through the subsequent virsh start.
pub fn check(commands: &mut impl Commands, root: &Path, config: &Value, slot: &str) -> io::Result<(bool, Value)> {
    check_at(commands, root, config, slot, Path::new(CGROUP_ROOT), || {
        let mem = fs::read_to_string("/proc/meminfo")?;
        Ok((
            std::thread::available_parallelism()?.get() as u64,
            mem_kib(&mem, "MemTotal:")?.saturating_mul(1024),
            mem_kib(&mem, "MemAvailable:")?,
        ))
    })
}

fn check_at(
    commands: &mut impl Commands,
    root: &Path,
    config: &Value,
    slot: &str,
    cgroup: &Path,
    machine: impl FnOnce() -> io::Result<(u64, u64, u64)>,
) -> io::Result<(bool, Value)> {
    let bad_config = || io::Error::other("invalid Edi admission configuration");
    let threshold = |field: &str| config[field].as_u64().ok_or_else(bad_config);
    let limits = effective_limits(commands, cgroup)?;
    let Limits {
        quota,
        period,
        high,
        max,
    } = limits;
    if (quota, period, high, max)
        != (
            threshold("cpu_quota")?,
            threshold("cpu_period")?,
            threshold("memory_high")?,
            threshold("memory_max")?,
        )
    {
        return Err(super::lifecycle::refuse("effective kernel caps differ from approval"));
    }
    let (cpu_count, total_bytes, available_kib) = machine()?;
    validate_limits(limits, cpu_count, total_bytes)?;
    let (cpus, kib, active) = domain_allocations(commands, slot)?;
    let (disk, _) = crate::sys_unix::statvfs(&root.join("slots").join(slot))?;
    let gpu = output(
        commands,
        &["nvidia-smi", "--query-gpu=memory.free", "--format=csv,noheader,nounits"],
    )?;
    let gpu = gpu.trim().parse::<u64>().map_err(io::Error::other)?;
    let failed: Vec<_> = [
        ("cpu_quota", cpus.saturating_mul(period), quota),
        ("memory_max", kib, max / 1024),
        ("mem_available", 8 * (1 << 20), available_kib),
        ("disk", threshold("min_disk_gib")?.saturating_mul(1 << 30), disk),
        ("gpu_free", threshold("min_gpu_mib")?, gpu),
    ]
    .into_iter()
    .filter_map(|(name, required, available)| (required > available).then_some(name))
    .collect();
    let mut detail = json!({"slot":slot,"active":active,"quota":quota,"period":period,"memory_high":high,
        "memory_max":max,"mem_available_kib":available_kib,"disk_free":disk,"gpu_free_mib":gpu});
    if !failed.is_empty() {
        detail["failed_conditions"] = json!(failed);
    }
    Ok((failed.is_empty(), detail))
}

type Allocations = (u64, u64, serde_json::Map<String, Value>);

pub(super) fn domain_allocations(commands: &mut impl Commands, slot: &str) -> io::Result<Allocations> {
    let domain = format!("vgpu-round-{slot}");
    let names = output(commands, &["virsh", "list", "--name"])?;
    if names.lines().any(|line| line == domain) {
        return Err(super::lifecycle::refuse("child must be shut off"));
    }
    let mut active = serde_json::Map::new();
    let mut cpus = 0u64;
    let mut kib = 0u64;
    for name in names
        .lines()
        .filter(|name| name.starts_with("vgpu-round-"))
        .chain(std::iter::once(domain.as_str()))
    {
        let invalid = || super::lifecycle::refuse("unverified domain allocation or partition");
        if !name
            .strip_prefix("vgpu-round-")
            .is_some_and(|name| SLOTS[1..].contains(&name))
        {
            return Err(invalid());
        }
        let xml = output(commands, &["virsh", "dumpxml", name])?;
        let document = roxmltree::Document::parse(&xml).map_err(io::Error::other)?;
        let field = |key| document.root_element().children().find(|node| node.has_tag_name(key));
        let ram = |key| {
            field(key)
                .filter(|node| node.attribute("unit") == Some("KiB"))
                .and_then(|node| node.text()?.trim().parse::<u64>().ok())
                .ok_or_else(invalid)
        };
        let vcpus = field("vcpu")
            .and_then(|node| node.text()?.trim().parse::<u64>().ok())
            .ok_or_else(invalid)?;
        let allocated = ram("memory")?;
        if allocated != ram("currentMemory")?
            || field("resource").and_then(|node| node.children().find(|child| child.has_tag_name("partition"))?.text())
                != Some(PARTITION)
        {
            return Err(invalid());
        }
        cpus = cpus.saturating_add(vcpus.saturating_add(1));
        kib = kib.saturating_add(allocated);
        active.insert(name.into(), json!({"vcpus":vcpus,"kib":allocated}));
    }
    Ok((cpus, kib, active))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::exchange::Exchange;

    #[test]
    fn capacity_refusal_reports_every_failed_condition() {
        let root = std::env::temp_dir().join(format!("rounds-host-capacity-{}", std::process::id()));
        let slice = root.join(SLICE.trim_start_matches('/'));
        fs::create_dir_all(&slice).unwrap();
        fs::create_dir_all(root.join("slots/c04")).unwrap();
        fs::write(slice.join("cpu.max"), "100000 100000\n").unwrap();
        fs::write(slice.join("memory.high"), "1024\n").unwrap();
        fs::write(slice.join("memory.max"), "2048\n").unwrap();
        let config = json!({
            "cpu_quota": 100000, "cpu_period": 100000, "memory_high": 1024, "memory_max": 2048,
            "min_disk_gib": u64::MAX, "min_gpu_mib": 1024,
        });
        let (admitted, detail) = check_at(&mut CapacityHost, &root, &config, "c04", &root, || {
            Ok((2, 32 << 30, 7 << 20))
        })
        .unwrap();
        fs::remove_dir_all(&root).unwrap();

        assert!(!admitted);
        assert_eq!(
            detail["failed_conditions"],
            json!(["cpu_quota", "memory_max", "mem_available", "disk", "gpu_free"])
        );
        assert_eq!(detail["gpu_free_mib"], 512);
        assert_eq!(detail["mem_available_kib"], 7 << 20);
    }

    struct CapacityHost;

    impl Commands for CapacityHost {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            let stdout = match argv {
                ["systemctl", "show", "machine-vgpuwork.slice", ..] => {
                    format!("ControlGroup={SLICE}\nActiveState=active\n")
                }
                ["virsh", "list", "--name"] => String::new(),
                ["virsh", "dumpxml", "vgpu-round-c04"] => concat!(
                    "<domain><resource><partition>/machine/vgpuwork</partition></resource>",
                    "<vcpu>1</vcpu><memory unit='KiB'>4096</memory>",
                    "<currentMemory unit='KiB'>4096</currentMemory></domain>"
                )
                .into(),
                ["nvidia-smi", "--query-gpu=memory.free", "--format=csv,noheader,nounits"] => "512".into(),
                _ => panic!("unexpected command: {argv:?}"),
            };
            Ok(Exchange {
                exit: Some(0),
                stdout: Some(stdout),
                ..Default::default()
            })
        }
    }

    struct SliceReplay<'a> {
        root: &'a Path,
        active: bool,
    }

    impl Commands for SliceReplay<'_> {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            assert_eq!(
                argv,
                [
                    "systemctl",
                    "show",
                    "machine-vgpuwork.slice",
                    "-p",
                    "ActiveState",
                    "-p",
                    "ControlGroup"
                ]
            );
            let lock = fs::File::open(self.root.join("ledger.lock"))?;
            assert!(matches!(lock.try_lock(), Err(fs::TryLockError::WouldBlock)));
            let state = if self.active { "active" } else { "inactive" };
            Ok(Exchange {
                exit: Some(0),
                stdout: Some(format!("ControlGroup={SLICE}\nActiveState={state}\n")),
                ..Default::default()
            })
        }
    }

    #[test]
    fn host_adopt_replays_effective_slice_and_refusals() {
        let root = std::env::temp_dir().join(format!("rounds-host-adopt-{}", std::process::id()));
        let cgroup = root.join("cgroup");
        let slice = cgroup.join(SLICE.trim_start_matches('/'));
        fs::create_dir_all(&slice).unwrap();
        fs::write(root.join("ledger.lock"), "").unwrap();
        let config_path = root.join("config.json");
        // NATIVE-1 phase3x hostsetup/config.json.after, with the capture's
        // directory listing removed. Restore the stale, pre-rounding value.
        let captured = include_str!("../../../../tests/fixtures/host/edi-hostsetup-config.json");
        let stale = captured.replace("60740702208", "60740705894");
        fs::write(&config_path, &stale).unwrap();
        fs::write(slice.join("cpu.max"), "1600000 100000\n").unwrap();
        fs::write(slice.join("memory.high"), "60740702208\n").unwrap();
        fs::write(slice.join("memory.max"), "67489673216\n").unwrap();
        let replay = |active, thresholds| {
            adopt_at(
                &mut SliceReplay { root: &root, active },
                &root,
                &cgroup,
                thresholds,
                &|| false,
                || Ok((32, 135_000_000_000)),
            )
        };

        let mut expected: Value = serde_json::from_str(&stale).unwrap();
        expected["admission"]["memory_high"] = json!(60740702208_u64);
        assert_eq!(replay(true, [None, None]).unwrap(), expected["admission"]);
        let saved: Value = serde_json::from_slice(&fs::read(&config_path).unwrap()).unwrap();
        assert_eq!(saved, expected);
        let adopted = fs::read_to_string(&config_path).unwrap();
        let (prefix, entry) = captured.split_once("\n \"admission\": ").unwrap();
        let (_, suffix) = entry.rsplit_once("\n}").unwrap();
        let (actual_prefix, actual_entry) = adopted.split_once("\n \"admission\": ").unwrap();
        let (_, actual_suffix) = actual_entry.rsplit_once("\n}").unwrap();
        assert_eq!(actual_prefix.as_bytes(), prefix.as_bytes());
        assert_eq!(actual_suffix.as_bytes(), suffix.as_bytes());
        let old_mtime = std::time::UNIX_EPOCH + std::time::Duration::from_secs(946_684_800);
        fs::File::open(&config_path).unwrap().set_modified(old_mtime).unwrap();
        assert_eq!(replay(true, [None, None]).unwrap(), expected["admission"]);
        assert_eq!(fs::read(&config_path).unwrap(), adopted.as_bytes());
        assert_eq!(
            fs::metadata(&config_path).unwrap().modified().unwrap(),
            old_mtime,
            "matching admission must leave config.json untouched",
        );
        expected["admission"]["min_disk_gib"] = json!(40);
        expected["admission"]["min_gpu_mib"] = json!(8192);
        assert_eq!(replay(true, [Some(40), Some(8192)]).unwrap(), expected["admission"]);
        let approved = fs::read(&config_path).unwrap();
        assert_eq!(serde_json::from_slice::<Value>(&approved).unwrap(), expected);

        let error = replay(false, [None, None]).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
        assert_eq!(error.to_string(), "systemd aggregate slice inactive or mismatched");
        assert_eq!(fs::read(&config_path).unwrap(), approved);

        for (file, over_limit, effective) in [
            ("cpu.max", "1600001 100000", "1600000 100000"),
            ("memory.high", "60750000001", "60740702208"),
            ("memory.max", "67500000001", "67489673216"),
            ("memory.max", "max", "67489673216"),
        ] {
            fs::write(slice.join(file), over_limit).unwrap();
            let error = replay(true, [None, None]).unwrap_err();
            assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
            assert_eq!(error.to_string(), "effective Edi limits exceed half of the machine");
            assert_eq!(fs::read(&config_path).unwrap(), approved);
            fs::write(slice.join(file), effective).unwrap();
        }

        fs::remove_file(&config_path).unwrap();
        let error = replay(true, [None, None]).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
        assert_eq!(error.to_string(), "host config.json is absent");
        assert!(!config_path.exists());
        fs::remove_dir_all(&root).unwrap();
    }

    struct FakeHost {
        running: &'static str,
        starting: &'static str,
    }

    impl Commands for FakeHost {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            let stdout = match argv {
                ["virsh", "list", "--name"] => "vgpu-round-c01\nunrelated\n".into(),
                ["virsh", "dumpxml", domain @ ("vgpu-round-c01" | "vgpu-round-c04")] => {
                    let resource = if *domain == "vgpu-round-c01" {
                        self.running
                    } else {
                        self.starting
                    };
                    format!(
                        "<domain><vcpu>2</vcpu><memory unit='KiB'>4096</memory>\
                         <currentMemory unit='KiB'>4096</currentMemory>{resource}</domain>"
                    )
                }
                _ => panic!("unexpected command: {argv:?}"),
            };
            Ok(Exchange {
                exit: Some(0),
                stdout: Some(stdout),
                ..Default::default()
            })
        }
    }

    #[test]
    fn admission_requires_approved_partition_for_running_and_starting_slots() {
        let approved = "<resource><partition>/machine/vgpuwork</partition></resource>";
        let wrong = "<resource><partition>/vgpuwork</partition></resource>";
        let mut host = FakeHost {
            running: approved,
            starting: approved,
        };
        let (cpus, kib, domains) = domain_allocations(&mut host, "c04").unwrap();
        assert_eq!((cpus, kib), (6, 8192));
        assert_eq!(domains.keys().collect::<Vec<_>>(), ["vgpu-round-c01", "vgpu-round-c04"]);
        for (running, starting) in [(wrong, approved), (approved, wrong), ("", approved), (approved, "")] {
            let error = domain_allocations(&mut FakeHost { running, starting }, "c04").unwrap_err();
            assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
            assert_eq!(error.to_string(), "unverified domain allocation or partition");
        }
    }
}
