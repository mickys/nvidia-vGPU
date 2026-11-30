#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Cold boot a round child again and again with the vGPU as the only display, with
desktop flipping on and off in alternating blocks, until every boot has reached a
desktop session or one has not (card #76).

The child must already have the driver installed and the emulated VGA disabled.
Each boot is `vgpu-rounds child stop` and `child start`. A boot logs on when
explorer.exe runs under a user within --limit seconds. After each such boot the
guest's state is recorded: displays, DWM and its UMD, the flip switch, the
miniport's MPO3 counters, and a bugcheck check. A boot that does not log on ends
the run: its state is collected and the guest is left running, untouched.

The caller owns the slot and its lock.
"""

import argparse
import json
from pathlib import Path
import sys
import time

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import dwm_soak  # noqa: E402

RECORD = r"""
$ErrorActionPreference='SilentlyContinue'
$os=Get-CimInstance Win32_OperatingSystem; $boot=$os.LastBootUpTime
$r=[ordered]@{}
$r.booted=$boot.ToString('o')
$r.driver=(Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -like 'PCI\VEN_10DE&DEV_26B1*').DriverVersion
$r.displays=@(Get-PnpDevice -PresentOnly -Class Display | ForEach-Object { "$($_.FriendlyName)=$($_.Status)" })
$r.flip_env="$([Environment]::GetEnvironmentVariable('OSVGPU_FLIP_PRIMARIES','Machine'))"
$r.hiberboot="$((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Power').HiberbootEnabled)"
$dwm=@(Get-Process dwm)
$r.dwm_count=$dwm.Count
$r.dwm_umd=[bool]($dwm | ForEach-Object { $_.Modules } | Where-Object ModuleName -eq 'osvgpu-wddm-umd.dll')
$key='HKLM:\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters'
$p=Get-ItemProperty $key
foreach($n in 'Mpo3CallCountTrace','Mpo3DisableCountTrace','Mpo3EnabledRejectionCountTrace'){
  $r[$n]=$p.$n
  # Cleared so that the next boot's record can only hold its own counts.
  Remove-ItemProperty $key -Name $n
}
$r.minidumps=@(Get-ChildItem C:\Windows\Minidump).Count
$m=Get-Item C:\Windows\MEMORY.DMP
$r.memory_dmp=if($m){"$($m.LastWriteTime.ToString('o')) $($m.Length)"}else{'none'}
$r.live_kernel_reports=@(Get-ChildItem C:\Windows\LiveKernelReports -Recurse -File -Filter *.dmp | Where-Object LastWriteTime -gt $boot | ForEach-Object Name)
$r.bugcheck_events=@(Get-WinEvent -FilterHashtable @{LogName='System';Id=1001;StartTime=$boot} | Where-Object ProviderName -match 'BugCheck|WER-SystemErrorReporting').Count
$r.kernel_power_41=@(Get-WinEvent -FilterHashtable @{LogName='System';Id=41;StartTime=$boot} | ForEach-Object { $d=@{}; ([xml]$_.ToXml()).Event.EventData.Data | ForEach-Object { $d[$_.Name]=$_.'#text' }; "BugcheckCode=$($d['BugcheckCode'])" })
$r.app_faults=@(Get-WinEvent -FilterHashtable @{LogName='Application';Id=1000,1002;StartTime=$boot} | ForEach-Object { if($_.Id -eq 1000){"crash $($_.Properties[0].Value) $($_.Properties[6].Value) $($_.Properties[3].Value)"}else{"hang $($_.Properties[0].Value)"} })
$r.dwm_exits=@(Get-WinEvent -FilterHashtable @{LogName='Application';ProviderName='Dwminit';StartTime=$boot}).Count
$r.display_timeouts=@(Get-WinEvent -FilterHashtable @{LogName='System';Id=4101;StartTime=$boot}).Count
$r | ConvertTo-Json -Compress -Depth 4
"""

STUCK = r"""
$ErrorActionPreference='SilentlyContinue'
$boot=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime
"booted $($boot.ToString('o')) now $((Get-Date).ToString('o'))"
'--- sessions'; qwinsta.exe
'--- processes'
Get-CimInstance Win32_Process | Sort-Object SessionId,ProcessId | ForEach-Object { "$($_.SessionId) $($_.ProcessId) parent=$($_.ParentProcessId) $($_.Name) created=$($_.CreationDate.ToString('HH:mm:ss.fff'))" }
'--- threads of the logon processes (state / wait reason)'
foreach($proc in Get-Process winlogon,LogonUI,dwm,userinit,explorer,sihost,csrss,fontdrvhost) {
  $t=@($proc.Threads)
  "$($proc.Name)($($proc.Id)) session=$($proc.SessionId) cpu=$($proc.CPU) responding=$($proc.Responding) threads=$($t.Count): $((($t | Group-Object { "$($_.ThreadState)/$(if($_.ThreadState -eq 'Wait'){$_.WaitReason})" }) | ForEach-Object { "$($_.Name)x$($_.Count)" }) -join ' ')"
  "  osvgpu modules: $((@($proc.Modules | Where-Object ModuleName -like 'osvgpu*' | ForEach-Object ModuleName)) -join ',')"
}
'--- cpu use over 5 s (top 10)'
$a=@{}; Get-Process | ForEach-Object { $a[$_.Id]=$_.CPU }; Start-Sleep 5
Get-Process | ForEach-Object { [pscustomobject]@{n=$_.Name;i=$_.Id;d=($_.CPU - $a[$_.Id])} } | Sort-Object d -Descending | Select-Object -First 10 | ForEach-Object { "$($_.n)($($_.i)) $([math]::Round($_.d,2)) s" }
'--- logons since boot'
Get-WinEvent -FilterHashtable @{LogName='Security';Id=4624,4625,4634;StartTime=$boot} | Select-Object -First 60 | ForEach-Object { "$($_.TimeCreated.ToString('HH:mm:ss.fff')) $($_.Id) account=$($_.Properties[5].Value) type=$($_.Properties[8].Value)" }
foreach($log in 'System','Application','Microsoft-Windows-Winlogon/Operational') {
  "--- $log since boot"
  Get-WinEvent -FilterHashtable @{LogName=$log;StartTime=$boot} | Sort-Object TimeCreated | Select-Object -Last 150 | ForEach-Object { "$($_.TimeCreated.ToString('HH:mm:ss.fff')) $($_.Id) $($_.LevelDisplayName) $($_.ProviderName): $(("$($_.Message)" -replace '\s+',' ') -replace '(.{300}).*','$1')" }
}
'--- miniport registry'
Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters' | Format-List * | Out-String -Width 300
"""

SET_FLIP = "[Environment]::SetEnvironmentVariable('OSVGPU_FLIP_PRIMARIES',{value},'Machine')\n" \
           "\"flip_env='$([Environment]::GetEnvironmentVariable('OSVGPU_FLIP_PRIMARIES','Machine'))'\""


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default="edi")
    parser.add_argument("--slot", required=True, choices=["c01", "c02", "c03", "c04"])
    parser.add_argument("--per-arm", type=int, default=50)
    parser.add_argument("--block", type=int, default=10)
    parser.add_argument("--limit", type=int, default=600, help="seconds to wait for a desktop session")
    parser.add_argument("--expect-version", required=True)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args(argv)
    args.out.mkdir(parents=True, exist_ok=True)
    guest = dwm_soak.Guest(args.host, args.slot)
    records = args.out / "boots.jsonl"
    done = {"on": 0, "off": 0}
    number = 0
    while min(done.values()) < args.per_arm:
        for arm in ("on", "off"):
            count = min(args.block, args.per_arm - done[arm])
            if count <= 0:
                continue
            print(guest.command(SET_FLIP.format(value="'1'" if arm == "on" else "$null")).strip(), flush=True)
            for _ in range(count):
                number += 1
                host = guest.ssh(["sh", "-c", "nvidia-smi >/dev/null && dmesg | grep -c 'NVRM: Xid' || true"],
                                 timeout=60).stdout.strip()
                stop = guest.ssh(["vgpu-rounds", "child", "stop", args.slot, "--require-clean"], check=False)
                started = time.monotonic()
                guest.ssh(["vgpu-rounds", "child", "start", args.slot], timeout=1000)
                agent_up = time.monotonic() - started
                try:
                    user = dwm_soak.wait_for_logon(guest, args.limit)
                except dwm_soak.GuestError as error:
                    print(f"boot {number} flips {arm}: STUCK: {error}", flush=True)
                    state = guest.command(STUCK, 600)
                    (args.out / f"stuck-boot-{number}-{arm}.log").write_text(state)
                    print(f"boot {number}: state saved; guest left running", flush=True)
                    return 2
                logon = time.monotonic() - started
                time.sleep(20)
                record = json.loads(guest.command(RECORD).strip().splitlines()[-1])
                done[arm] += 1
                record = {"boot": number, "arm": arm, "arm_boot": done[arm], "user": user,
                          "stop_before_clean": stop.returncode == 0, "host_xid_lines": host,
                          "start_to_agent_s": round(agent_up), "start_to_logon_s": round(logon), **record}
                with records.open("a") as stream:
                    stream.write(json.dumps(record) + "\n")
                calls = record["Mpo3CallCountTrace"]
                print(f"boot {number} flips {arm} ({done[arm]}/{args.per_arm}): logon {record['start_to_logon_s']}s "
                      f"dwm_umd={record['dwm_umd']} mpo3={calls}/{record['Mpo3DisableCountTrace']} "
                      f"bugcheck={record['bugcheck_events']} dumps={record['minidumps']} "
                      f"dwm_exits={record['dwm_exits']} faults={len(record['app_faults'])} "
                      f"xid={host} clean_stop={record['stop_before_clean']}", flush=True)
                if record["driver"] != args.expect_version or host != "0":
                    print(f"boot {number}: unexpected driver {record['driver']} or host Xid {host}; stopping",
                          flush=True)
                    return 3
    print(f"every boot logged on: flips on {done['on']}, off {done['off']}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
