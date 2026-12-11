# SPDX-License-Identifier: AGPL-3.0-or-later
# Run by the installer (PKG-1): "stop" stops all services switchyard-pipe@* and remembers the running ones,
# "start" starts the remembered ones again, "forget" stops all and forgets. PowerShell 2 compatible.
param([Parameter(Mandatory = $true)] [string] $Action)
$list = Join-Path $env:ProgramData 'switchyard-pipe\restart.txt'
$services = @(Get-Service -Name 'switchyard-pipe@*' -ErrorAction SilentlyContinue)
if ($Action -eq 'start') {
    if (Test-Path $list) {
        foreach ($name in (Get-Content $list)) {
            if ($name) { Start-Service -Name $name -ErrorAction SilentlyContinue }
        }
        Remove-Item $list -Force -ErrorAction SilentlyContinue
    }
    exit 0
}
$running = @($services | Where-Object { $_.Status -ne 'Stopped' } | ForEach-Object { $_.Name })
if ($Action -eq 'stop' -and $running.Count -gt 0) {
    $known = @()
    if (Test-Path $list) { $known = @(Get-Content $list) }
    @($known + $running | Sort-Object -Unique) | Set-Content -Path $list -Encoding ASCII
}
if ($Action -eq 'forget') { Remove-Item $list -Force -ErrorAction SilentlyContinue }
foreach ($name in $running) { Stop-Service -Name $name -Force -ErrorAction SilentlyContinue }
exit 0
