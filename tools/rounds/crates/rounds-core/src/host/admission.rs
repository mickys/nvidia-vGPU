use super::{Commands, SLOTS, output};
use serde_json::{Value, json};
use std::fs;
use std::io;
use std::path::Path;

const SLICE: &str = "/machine.slice/machine-vgpuwork.slice";
pub(super) const PARTITION: &str = "/machine/vgpuwork";

/// The caller holds ledger.lock through the subsequent virsh start.
pub fn check(commands: &mut impl Commands, root: &Path, config: &Value, slot: &str) -> io::Result<(bool, Value)> {
    let bad_config = || io::Error::other("invalid Edi admission configuration");
    let threshold = |field: &str| config[field].as_u64().ok_or_else(bad_config);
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
    let dir = Path::new("/sys/fs/cgroup").join(SLICE.trim_start_matches('/'));
    let cpu = fs::read_to_string(dir.join("cpu.max"))?;
    let cpu: Vec<u64> = cpu
        .split_whitespace()
        .map(str::parse)
        .collect::<Result<_, _>>()
        .map_err(io::Error::other)?;
    let [quota, period] = cpu[..] else {
        return Err(bad_config());
    };
    let memory = |file| -> io::Result<u64> {
        fs::read_to_string(dir.join(file))?
            .trim()
            .parse()
            .map_err(io::Error::other)
    };
    let high = memory("memory.high")?;
    let max = memory("memory.max")?;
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
    let mem = fs::read_to_string("/proc/meminfo")?;
    let mem_kib = |name| -> io::Result<u64> {
        mem.lines()
            .find_map(|line| line.strip_prefix(name))
            .and_then(|line| line.split_whitespace().next())
            .and_then(|value| value.parse().ok())
            .ok_or_else(bad_config)
    };
    let total_bytes = mem_kib("MemTotal:")?.saturating_mul(1024);
    let available_kib = mem_kib("MemAvailable:")?;
    let cpu_count = std::thread::available_parallelism()?.get() as u64;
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
    let (cpus, kib, active) = domain_allocations(commands, slot)?;
    let (disk, _) = crate::sys_unix::statvfs(&root.join("slots").join(slot))?;
    let gpu = output(
        commands,
        &["nvidia-smi", "--query-gpu=memory.free", "--format=csv,noheader,nounits"],
    )?;
    let gpu = gpu.trim().parse::<u64>().map_err(io::Error::other)?;
    let admitted = cpus.saturating_mul(period) <= quota
        && kib <= max / 1024
        && available_kib >= 8 * (1 << 20)
        && disk >= threshold("min_disk_gib")?.saturating_mul(1 << 30)
        && gpu >= threshold("min_gpu_mib")?;
    Ok((
        admitted,
        json!({"slot":slot,"active":active,"quota":quota,"period":period,"memory_high":high,
        "memory_max":max,"mem_available_kib":available_kib,"disk_free":disk,"gpu_free_mib":gpu}),
    ))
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
