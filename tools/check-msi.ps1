# SPDX-License-Identifier: AGPL-3.0-or-later
# Checks the dialogs of MSI files for accessibility:
#   pictures come from a property, so that they can be left out in high contrast
#   every input field has a name for screen readers
#   buttons in the same dialog have different texts
param([Parameter(Mandatory)][string[]]$Path)
$ErrorActionPreference = 'Stop'

function Invoke-Com($o, [string]$m, [string]$kind, [object[]]$a) { [System.__ComObject].InvokeMember($m, $kind, $null, $o, $a) }
function Read-Table($db, [string]$sql, [int]$columns) {
    $view = Invoke-Com $db OpenView InvokeMethod @($sql)
    [void](Invoke-Com $view Execute InvokeMethod $null)
    while ($rec = Invoke-Com $view Fetch InvokeMethod $null) {
        $row = New-Object string[] $columns
        for ($i = 1; $i -le $columns; $i++) { $row[$i - 1] = Invoke-Com $rec StringData GetProperty @($i) }
        , $row
    }
    [void](Invoke-Com $view Close InvokeMethod $null)
}

$bad = 0
$wi = New-Object -ComObject WindowsInstaller.Installer
foreach ($f in Get-Item $Path) {
    $db = Invoke-Com $wi OpenDatabase InvokeMethod @($f.FullName, 0)
    $count = 0
    $controls = @()
    # an MSI without dialogs has no Control table
    if ((Invoke-Com $db TablePersistent GetProperty @('Control')) -eq 1) {
        $controls = Read-Table $db 'SELECT `Dialog_`, `Control`, `Type`, `Text`, `Control_Next`, `X`, `Y` FROM `Control`' 7
    }
    foreach ($d in $controls | Group-Object { $_[0] }) {
        $count++
        $msg = @()
        foreach ($c in $d.Group) {
            $id, $type, $text = $c[1..3]
            if ($type -eq 'Bitmap' -and $text -notmatch '^\[\w+\]$') { $msg += "picture $id is not a property" }
            # Windows Installer names a PathEdit by its own text and an Edit by the text before it in the tab order;
            # BrowseDlg comes from WiX
            if ($type -eq 'PathEdit' -and -not $text -and $d.Name -ne 'BrowseDlg') { $msg += "field $id has no name" }
            if ($type -in 'Edit', 'MaskedEdit') {
                $label = $d.Group | Where-Object { $_[4] -eq $id }
                if (-not $label -or $label[2] -ne 'Text' -or -not $label[3]) { $msg += "field $id has no name" }
            }
        }
        # buttons at the same position replace each other
        $d.Group | Where-Object { $_[2] -eq 'PushButton' } | Group-Object { $_[3] -replace '&' } |
            Where-Object { @($_.Group | ForEach-Object { "$($_[5]),$($_[6])" } | Select-Object -Unique).Count -gt 1 } |
            ForEach-Object { $msg += "several buttons are called '$($_.Name)'" }
        foreach ($m in $msg) { "::error::$($f.Name), dialog $($d.Name): $m"; $bad++ }
    }
    "$($f.Name): $count dialogs checked"
}
if ($bad) { exit 1 }
