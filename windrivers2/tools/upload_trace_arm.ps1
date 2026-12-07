# Record the driver's upload and map events from the next boot on (SYSTEM, on a
# disposable child). Replay the tracerpt export with the Rust upload collector.
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force C:\ProgramData\osvgpu | Out-Null
Remove-Item C:\ProgramData\osvgpu\upload*.etl, C:\ProgramData\osvgpu\upload.csv -ErrorAction SilentlyContinue
$key = 'HKLM:\SYSTEM\CurrentControlSet\Control\WMI\Autologger\osvgpu-upload'
New-Item -Force $key | Out-Null
$session = @{ Guid = '{6c1a7b0e-52f4-4d0b-9a57-0f6a3f1b2c9d}'; Start = 1; BufferSize = 1024
    MinimumBuffers = 8; MaximumBuffers = 64; LogFileMode = 1; MaxFileSize = 512 }
foreach ($name in $session.Keys) {
    $type = if ($name -eq 'Guid') { 'String' } else { 'DWord' }
    New-ItemProperty $key -Name $name -PropertyType $type -Value $session[$name] -Force | Out-Null
}
New-ItemProperty $key -Name FileName -PropertyType String -Value 'C:\ProgramData\osvgpu\upload.etl' -Force | Out-Null
$provider = "$key\{922f7743-a85b-4eb7-8eed-918618c46065}"
New-Item -Force $provider | Out-Null
New-ItemProperty $provider -Name Enabled -PropertyType DWord -Value 1 -Force | Out-Null
New-ItemProperty $provider -Name EnableLevel -PropertyType DWord -Value 5 -Force | Out-Null
New-ItemProperty $provider -Name MatchAnyKeyword -PropertyType QWord -Value 2 -Force | Out-Null
# A fast startup would resume the old session instead of booting.
New-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Power' -Name HiberbootEnabled -PropertyType DWord -Value 0 -Force | Out-Null
'armed'
