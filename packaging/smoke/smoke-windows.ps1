# SPDX-License-Identifier: AGPL-3.0-or-later
# Release smoke test (TST-6) as administrator: install the MSI from <dir>, check the version, the installed
# files and folders, run two instances over loopback with one record through the pipe and back, uninstall.
# Usage: smoke-windows.ps1 -Dir <dir> -Version X.Y.Z -Arch x64|arm64
param(
    [Parameter(Mandatory)] [string] $Dir,
    [Parameter(Mandatory)] [string] $Version,
    [Parameter(Mandatory)] [ValidateSet('x64', 'arm64')] [string] $Arch
)
$ErrorActionPreference = 'Stop'
$Dir = Resolve-Path $Dir
$bin = "$env:ProgramFiles\switchyard-pipe"
$exe = "$bin\switchyard-pipe.exe"
$port = 47811

function Invoke-Msi([string[]] $Arguments) {
    $p = Start-Process msiexec.exe -ArgumentList $Arguments -Wait -PassThru
    if ($p.ExitCode -ne 0) { throw "msiexec $($Arguments -join ' ') failed: $($p.ExitCode)" }
}
function Assert([bool] $Condition, [string] $What) {
    if (-not $Condition) { throw "smoke test failed: $What" }
}
# The client fails pipe connections while the server is not listening yet.
function Wait-Ready([string] $Conf) {
    $deadline = (Get-Date).AddSeconds(30)
    while ($true) {
        & $exe $Conf status *> $null
        if ($LASTEXITCODE -eq 0) { return }
        Assert ((Get-Date) -lt $deadline) "ready: $Conf"
        Start-Sleep -Milliseconds 100
    }
}

$msi = "$Dir\switchyard-pipe-$Version-$Arch.msi"
Invoke-Msi @('/i', $msi, '/qn')
Assert ((& $exe --version) -eq "switchyard-pipe $Version") 'version'
foreach ($file in 'LICENSE.txt', 'NOTICE.txt', 'example.conf') { Assert (Test-Path "$bin\$file") $file }
$machinePath = [Environment]::GetEnvironmentVariable('PATH', 'Machine')
Assert (($machinePath -split ';') -contains "$bin\") 'program folder in PATH'
$config = "$env:ProgramData\switchyard-pipe\Config"
$acl = Get-Acl $config
Assert ($acl.AreAccessRulesProtected) 'configuration folder protected'
$sids = $acl.Access | ForEach-Object { $_.IdentityReference.Translate([Security.Principal.SecurityIdentifier]).Value }
Assert (-not ($sids | Where-Object { $_ -notin 'S-1-5-18', 'S-1-5-32-544' })) 'configuration folder: SYSTEM and administrators only'
Assert (Test-Path 'HKLM:\SYSTEM\CurrentControlSet\Services\EventLog\Application\switchyard-pipe') 'event source'

# Two instances in the foreground, one record through the pipe and back.
$work = Join-Path ([IO.Path]::GetTempPath()) "swp-smoke-$PID"
New-Item -ItemType Directory -Force $work | Out-Null
function Get-Key([string[]] $Pair, [string] $Name) {
    ($Pair | Where-Object { $_ -like "${Name}: *" }).Substring($Name.Length + 2)
}
$a = & $exe --genkey
$b = & $exe --genkey
$echo = "swp-smoke-echo-$PID"
$app = "swp-smoke-app-$PID"
@"
[General]
listen_port = $port
listen = 127.0.0.1
log_level = DEBUG
[Server]
private_key = $(Get-Key $a PrivateKey)
public_key = $(Get-Key $b PublicKey)
pipe_name = $echo
mode = stream
"@ | Set-Content -Encoding ASCII "$work\smoke-server.conf"
@"
[General]
log_level = DEBUG
[Client]
private_key = $(Get-Key $b PrivateKey)
public_key = $(Get-Key $a PublicKey)
pipe_name = $app
mode = stream
host = 127.0.0.1:$port
"@ | Set-Content -Encoding ASCII "$work\smoke-client.conf"
# CFG-9: only SYSTEM, administrators and the running user.
foreach ($file in "$work\smoke-server.conf", "$work\smoke-client.conf") {
    $me = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    & icacls $file /inheritance:r /grant:r "*S-1-5-18:F" "*S-1-5-32-544:F" "*${me}:F" | Out-Null
    & $exe $file -t
    Assert ($LASTEXITCODE -eq 0) "configuration $file"
}

$echoJob = Start-Job -ArgumentList $echo -ScriptBlock {
    param($name)
    $pipe = New-Object IO.Pipes.NamedPipeServerStream($name, 'InOut', 4, 'Byte', 'None')
    $pipe.WaitForConnection()
    $buffer = New-Object byte[] 65536
    while (($n = $pipe.Read($buffer, 0, $buffer.Length)) -gt 0) { $pipe.Write($buffer, 0, $n); $pipe.Flush() }
    $pipe.Dispose()
}
$deadline = (Get-Date).AddSeconds(30)
while (-not (Get-ChildItem '\\.\pipe\' | Where-Object { $_.Name -eq $echo })) {
    Assert ((Get-Date) -lt $deadline) 'echo pipe'
    Start-Sleep -Milliseconds 100
}
$server =Start-Process -FilePath $exe -ArgumentList "`"$work\smoke-server.conf`" -c" -PassThru -NoNewWindow `
    -RedirectStandardError "$work\server.log"
Wait-Ready "$work\smoke-server.conf"
$client = Start-Process -FilePath $exe -ArgumentList "`"$work\smoke-client.conf`" -c" -PassThru -NoNewWindow `
    -RedirectStandardError "$work\client.log"
try {
    $pipe = New-Object IO.Pipes.NamedPipeClientStream('.', $app, 'InOut')
    $pipe.Connect(30000)
    $text = 'hello through switchyard-pipe'
    $bytes = [Text.Encoding]::ASCII.GetBytes($text)
    $pipe.Write($bytes, 0, $bytes.Length)
    $buffer = New-Object byte[] 4096
    $got = ''
    $task = $null
    while ($got.Length -lt $text.Length) {
        $task = $pipe.ReadAsync($buffer, 0, $buffer.Length)
        if (-not $task.Wait(30000)) { break }
        if ($task.Result -le 0) { break }
        $got += [Text.Encoding]::ASCII.GetString($buffer, 0, $task.Result)
    }
    $pipe.Dispose()
    Assert ($got -eq $text) "round trip: got '$got'"
    & $exe "$work\smoke-client.conf" status
    Assert ($LASTEXITCODE -eq 0) 'status'
}
finally {
    Stop-Process -Id $server.Id, $client.Id -ErrorAction SilentlyContinue
    Stop-Job $echoJob -ErrorAction SilentlyContinue
    foreach ($log in 'server.log', 'client.log') {
        "--- $log"
        Get-Content -Encoding UTF8 "$work\$log" -ErrorAction SilentlyContinue
    }
}

# A-16 over the service manager (TST-4): a service with an open data connection to an application that never
# reads stops after at most shutdown_timeout (2 s) plus a margin.
$hold = "swp-smoke-hold-$PID"
$app = "swp-smoke-app2-$PID"
$holdJob = Start-Job -ArgumentList $hold -ScriptBlock {
    param($name)
    $pipe = New-Object IO.Pipes.NamedPipeServerStream($name, 'InOut', 4, 'Byte', 'None')
    $pipe.WaitForConnection()
    Start-Sleep -Seconds 300
}
$deadline = (Get-Date).AddSeconds(30)
while (-not (Get-ChildItem '\\.\pipe\' | Where-Object { $_.Name -eq $hold })) {
    Assert ((Get-Date) -lt $deadline) 'hold pipe'
    Start-Sleep -Milliseconds 100
}
$service = "$config\smoke.conf"
@"
[General]
listen_port = $($port + 1)
listen = 127.0.0.1
shutdown_timeout = 2
[Server]
private_key = $(Get-Key $a PrivateKey)
public_key = $(Get-Key $b PublicKey)
pipe_name = $hold
mode = stream
"@ | Set-Content -Encoding ASCII $service
# CFG-9 for the service account: owner Administrators, access inherited from the protected folder.
& icacls $service /setowner "*S-1-5-32-544" | Out-Null
@"
[Client]
private_key = $(Get-Key $b PrivateKey)
public_key = $(Get-Key $a PublicKey)
pipe_name = $app
mode = stream
host = 127.0.0.1:$($port + 1)
"@ | Set-Content -Encoding ASCII "$work\smoke-client2.conf"
$me = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
& icacls "$work\smoke-client2.conf" /inheritance:r /grant:r "*S-1-5-18:F" "*S-1-5-32-544:F" "*${me}:F" | Out-Null
& $exe --register-service smoke
Assert ($LASTEXITCODE -eq 0) 'register the service (SVC-6)'
Assert ((Get-Service 'switchyard-pipe@smoke').Status -eq 'Running') 'service running (SVC-2)'
Wait-Ready $service
$client = Start-Process -FilePath $exe -ArgumentList "`"$work\smoke-client2.conf`" -c" -PassThru -NoNewWindow `
    -RedirectStandardError "$work\client2.log"
try {
    $pipe = New-Object IO.Pipes.NamedPipeClientStream('.', $app, 'InOut', 'Asynchronous')
    $pipe.Connect(30000)
    $flood = New-Object byte[] (8MB)
    $write = $pipe.WriteAsync($flood, 0, $flood.Length)
    $deadline = (Get-Date).AddSeconds(30)
    do {
        Assert ((Get-Date) -lt $deadline) 'data stuck at the service'
        Start-Sleep -Milliseconds 100
        $json = & $exe $service status --json
    } until ($json -match '"bytes_received":\d{6,}')
    $watch = [Diagnostics.Stopwatch]::StartNew()
    Stop-Service 'switchyard-pipe@smoke'
    "service stopped in $($watch.ElapsedMilliseconds) ms"
    Assert ($watch.ElapsedMilliseconds -le 4000) 'service stop within shutdown_timeout (A-16)'
    $pipe.Dispose()
}
finally {
    Stop-Process -Id $client.Id -ErrorAction SilentlyContinue
    Stop-Job $holdJob -ErrorAction SilentlyContinue
}
& $exe --unregister-service smoke
Assert ($LASTEXITCODE -eq 0) 'unregister the service (SVC-7)'
Assert (-not (Get-Service 'switchyard-pipe@smoke' -ErrorAction SilentlyContinue)) 'service removed'
Remove-Item $service

Invoke-Msi @('/x', $msi, '/qn')
Assert (-not (Test-Path $exe)) 'program removed'
Assert (Test-Path $config) 'configuration folder stays'
Remove-Item -Recurse -Force $work
'smoke test ok'
