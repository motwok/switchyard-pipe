# SPDX-License-Identifier: AGPL-3.0-or-later
# Builds switchyard-pipe-X.Y.Z-<arch>.msi (PKG-1) from a release program.
# Usage: build-windows.ps1 -BinDir <dir> -Version X.Y.Z -Arch x64|arm64 -OutDir <dir>
param(
    [Parameter(Mandatory)] [string] $BinDir,
    [Parameter(Mandatory)] [string] $Version,
    [Parameter(Mandatory)] [ValidateSet('x64', 'arm64')] [string] $Arch,
    [Parameter(Mandatory)] [string] $OutDir
)
$ErrorActionPreference = 'Stop'
$root = Resolve-Path "$PSScriptRoot\..\.."
New-Item -ItemType Directory -Force $OutDir | Out-Null
$OutDir = Resolve-Path $OutDir
$BinDir = Resolve-Path $BinDir

Push-Location $root
try {
    dotnet tool restore | Out-Null
    $extensions = dotnet tool run wix extension list
    foreach ($extension in 'WixToolset.Util.wixext', 'WixToolset.UI.wixext') {
        if (-not ($extensions -match "$extension 5.0.2")) {
            dotnet tool run wix extension add "$extension/5.0.2" | Out-Null
        }
    }

    # The license as RTF for the license page of the installer.
    $rtf = Join-Path ([IO.Path]::GetTempPath()) "switchyard-pipe-license-$PID.rtf"
    $lines = (Get-Content "$root\LICENSE") | ForEach-Object {
        $_.Replace('\', '\\').Replace('{', '\{').Replace('}', '\}')
    }
    $body = '{\rtf1\ansi\deff0{\fonttbl{\f0 Consolas;}}\f0\fs16 ' + ($lines -join "\par`r`n") + '}'
    [IO.File]::WriteAllText($rtf, $body, [Text.Encoding]::ASCII)

    $msi = "$OutDir\switchyard-pipe-$Version-$Arch.msi"
    dotnet tool run wix build -ext WixToolset.Util.wixext -ext WixToolset.UI.wixext -arch $Arch -pdbtype none `
        -o $msi -d "Version=$Version" -d "BinDir=$BinDir" -d "Root=$root" -d "LicenseRtf=$rtf" `
        -culture en-US -loc "$PSScriptRoot\bitmaps.wxl" "$PSScriptRoot\switchyard-pipe.wxs"
    if ($LASTEXITCODE -ne 0) { throw "wix build failed: $msi" }
    Remove-Item $rtf
    Split-Path -Leaf $msi
}
finally {
    Pop-Location
}
