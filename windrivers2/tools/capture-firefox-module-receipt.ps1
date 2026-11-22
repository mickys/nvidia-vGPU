# Capture an independent live process/module observation before measured frames.
[CmdletBinding()]
param([Parameter(Mandatory)][int]$ProcessId,
      [Parameter(Mandatory)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
if (Test-Path -LiteralPath $OutputPath) { throw 'Module receipt already exists' }
Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class BrowserModuleApi {
    [StructLayout(LayoutKind.Sequential)] public struct ModuleInfo {
        public IntPtr Base; public uint Size; public IntPtr Entry;
    }
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern IntPtr OpenProcess(uint access, bool inherit, uint pid);
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern bool GetProcessTimes(IntPtr process, out long created,
        out long exited, out long kernel, out long user);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    public static extern bool QueryFullProcessImageName(IntPtr process, uint flags,
        StringBuilder name, ref uint length);
    [DllImport("psapi.dll", SetLastError=true)]
    public static extern bool EnumProcessModulesEx(IntPtr process, IntPtr[] modules,
        uint bytes, out uint needed, uint flags);
    [DllImport("psapi.dll", SetLastError=true)]
    public static extern bool GetModuleInformation(IntPtr process, IntPtr module,
        out ModuleInfo info, uint bytes);
    [DllImport("psapi.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    public static extern uint GetModuleFileNameEx(IntPtr process, IntPtr module,
        StringBuilder name, uint length);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    public static extern uint QueryDosDevice(string device, StringBuilder target, uint length);
}
'@
function Assert-Win32($ok, $operation) {
    if (!$ok) { throw "$operation failed: $([Runtime.InteropServices.Marshal]::GetLastWin32Error())" }
}
function Get-NtPath($dos) {
    $drive = [IO.Path]::GetPathRoot($dos).TrimEnd('\')
    if ($drive -notmatch '^[A-Za-z]:$') { throw "Non-drive module path: $dos" }
    $target = [Text.StringBuilder]::new(32768)
    Assert-Win32 ([BrowserModuleApi]::QueryDosDevice($drive, $target, [uint32]$target.Capacity) -gt 0) 'QueryDosDevice'
    return $target.ToString().Split([char]0)[0] + $dos.Substring($drive.Length)
}
$handle = [BrowserModuleApi]::OpenProcess(0x1410, $false, [uint32]$ProcessId)
Assert-Win32 ($handle -ne [IntPtr]::Zero) 'OpenProcess'
try {
    [long]$created = 0; [long]$exited = 0; [long]$kernel = 0; [long]$user = 0
    Assert-Win32 ([BrowserModuleApi]::GetProcessTimes($handle, [ref]$created, [ref]$exited,
        [ref]$kernel, [ref]$user)) 'GetProcessTimes'
    $name = [Text.StringBuilder]::new(32768); [uint32]$length = $name.Capacity
    Assert-Win32 ([BrowserModuleApi]::QueryFullProcessImageName($handle, 0, $name, [ref]$length)) 'QueryFullProcessImageName'
    $image = Get-NtPath $name.ToString()
    $modules = [IntPtr[]]::new(4096); [uint32]$needed = 0
    Assert-Win32 ([BrowserModuleApi]::EnumProcessModulesEx($handle, $modules,
        [uint32]($modules.Length * [IntPtr]::Size), [ref]$needed, 3)) 'EnumProcessModulesEx'
    if ($needed -gt $modules.Length * [IntPtr]::Size) { throw 'Module enumeration overflow' }
    $found = @()
    for ($i = 0; $i -lt $needed / [IntPtr]::Size; $i++) {
        $path = [Text.StringBuilder]::new(32768)
        Assert-Win32 ([BrowserModuleApi]::GetModuleFileNameEx($handle, $modules[$i], $path,
            [uint32]$path.Capacity) -gt 0) 'GetModuleFileNameEx'
        $baseName = [IO.Path]::GetFileName($path.ToString()).ToLowerInvariant()
        if ($baseName -notin 'osvgpu-wddm-umd.dll', 'osvgpu-shader-compiler.dll') { continue }
        $info = [BrowserModuleApi+ModuleInfo]::new()
        Assert-Win32 ([BrowserModuleApi]::GetModuleInformation($handle, $modules[$i],
            [ref]$info, [uint32][Runtime.InteropServices.Marshal]::SizeOf([type][BrowserModuleApi+ModuleInfo]))) 'GetModuleInformation'
        $signature = Get-AuthenticodeSignature -LiteralPath $path.ToString()
        $file = Get-Item -LiteralPath $path.ToString()
        $found += [ordered]@{
            name = $baseName; path = (Get-NtPath $file.FullName)
            base = ('0x{0:x}' -f $info.Base.ToInt64()); size = [long]$info.Size
            installed_sha256 = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
            signature_status = $signature.Status.ToString()
            signer_thumbprint = if ($signature.SignerCertificate) { $signature.SignerCertificate.Thumbprint } else { $null }
        }
    }
    if ($found.Count -ne 2 -or @($found.name | Select-Object -Unique).Count -ne 2) {
        throw 'Expected two distinct loaded modules'
    }
    [ordered]@{
        source = 'GetProcessTimes/QueryFullProcessImageName/EnumProcessModulesEx/GetModuleInformation/GetModuleFileNameEx';
        observed_utc = [DateTime]::UtcNow.ToString('o'); pid = $ProcessId
        create_time = $created.ToString([Globalization.CultureInfo]::InvariantCulture)
        image = $image; modules = $found
    } | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $OutputPath -Encoding UTF8
} finally {
    [void][BrowserModuleApi]::CloseHandle($handle)
}
