[CmdletBinding()]
param(
    # Override for non-default ProgramData plugin package roots.
    # For portable OBS installs, copy the DLL and data folder manually (see README.md).
    [string]$ObsPluginDir = 'C:\ProgramData\obs-studio\plugins'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# 1. Refuse to install while OBS Studio is running.
$obsProc = @(Get-Process -Name 'obs64' -ErrorAction SilentlyContinue)
if ($obsProc.Count -gt 0) {
    throw 'OBS Studio (obs64.exe) is currently running. Please close OBS Studio and any VR apps, then re-run Install.ps1.'
}

# Locate payload whether run from an extracted release zip or from scripts\ in the repo.
$payloadRoot = if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'layer\XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.dll')) {
    $PSScriptRoot
} else {
    Join-Path (Split-Path -Parent $PSScriptRoot) 'dist'
}

$srcLayerDll = Join-Path $payloadRoot 'layer\XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.dll'
$srcManifest = Join-Path $payloadRoot 'layer\XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.json'
$srcPluginDir = Join-Path $payloadRoot 'obs-plugin\win-openxr-mirror-lite'
$srcPluginDll = Join-Path $srcPluginDir 'bin\64bit\win-openxr-mirror-lite.dll'

foreach ($f in @($srcLayerDll, $srcManifest, $srcPluginDll)) {
    if (-not (Test-Path -LiteralPath $f -PathType Leaf)) {
        throw "Required file not found: $f (run scripts\Build.ps1 first if building from source)."
    }
}

# 2. Verify write access to the OBS plugin root BEFORE touching %LOCALAPPDATA% or HKCU,
#    so a non-admin run fails cleanly without leaving a half-installed OpenXR layer.
$dstPluginDir = Join-Path $ObsPluginDir 'win-openxr-mirror-lite'
try {
    New-Item -ItemType Directory -Path $ObsPluginDir -Force | Out-Null
    $probeFile = Join-Path $ObsPluginDir ('.openxr-mirror-lite-write-test-' + [guid]::NewGuid().ToString('N'))
    [System.IO.File]::WriteAllText($probeFile, '')
    Remove-Item -LiteralPath $probeFile -Force
} catch [System.UnauthorizedAccessException] {
    throw "Permission denied writing to '$ObsPluginDir'. Re-run PowerShell as Administrator (or see README.md for portable OBS installs)."
}

# 3. Install OpenXR API layer into %LOCALAPPDATA%\OpenXRObsMirrorLite\layer (current Windows user)
$installLayerDir = Join-Path $env:LOCALAPPDATA 'OpenXRObsMirrorLite\layer'
New-Item -ItemType Directory -Path $installLayerDir -Force | Out-Null

$dstLayerDll = Join-Path $installLayerDir 'XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.dll'
$dstManifest = Join-Path $installLayerDir 'XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.json'

Copy-Item -LiteralPath $srcLayerDll -Destination $dstLayerDll -Force
$manifestText = Get-Content -Raw -LiteralPath $srcManifest
[System.IO.File]::WriteAllText($dstManifest, $manifestText, [System.Text.UTF8Encoding]::new($false))

$bytes = [System.IO.File]::ReadAllBytes($dstManifest)
if ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) {
    throw "Manifest unexpectedly has a UTF-8 BOM: $dstManifest"
}

# 4. Safely register in HKCU\Software\Khronos\OpenXR\1\ApiLayers\Implicit.
#    NEVER call New-Item -Force on an existing registry key (it wipes other layers such as OpenKneeboard).
$regPath = 'HKCU:\Software\Khronos\OpenXR\1\ApiLayers\Implicit'
Write-Host 'OpenXR implicit layers BEFORE install:'
if (Test-Path -LiteralPath $regPath) {
    (Get-ItemProperty -LiteralPath $regPath).PSObject.Properties |
        Where-Object { -not $_.Name.StartsWith('PS') } |
        ForEach-Object { Write-Host "  $($_.Name) = $($_.Value)" }
} else {
    Write-Host '  (creating registry key)'
    New-Item -Path $regPath -Force | Out-Null
}

New-ItemProperty -LiteralPath $regPath -Name $dstManifest -PropertyType DWord -Value 0 -Force | Out-Null

Write-Host 'OpenXR implicit layers AFTER install:'
(Get-ItemProperty -LiteralPath $regPath).PSObject.Properties |
    Where-Object { -not $_.Name.StartsWith('PS') } |
    ForEach-Object { Write-Host "  $($_.Name) = $($_.Value)" }

# 5. Install OBS plugin into C:\ProgramData\obs-studio\plugins\win-openxr-mirror-lite
try {
    if (Test-Path -LiteralPath $dstPluginDir) {
        $stamp = Get-Date -Format 'yyyy-MM-dd-HHmmss'
        $backupDir = Join-Path $env:LOCALAPPDATA "OpenXRObsMirrorLite\backups\$stamp-win-openxr-mirror-lite"
        New-Item -ItemType Directory -Path (Split-Path -Parent $backupDir) -Force | Out-Null
        Copy-Item -LiteralPath $dstPluginDir -Destination $backupDir -Recurse -Force
        Write-Host "Backed up previous OBS plugin to $backupDir"
    }
    New-Item -ItemType Directory -Path $dstPluginDir -Force | Out-Null
    Copy-Item -Path (Join-Path $srcPluginDir '*') -Destination $dstPluginDir -Recurse -Force
} catch [System.UnauthorizedAccessException] {
    throw "Permission denied writing to '$dstPluginDir'. Re-run PowerShell as Administrator (or see README.md for portable OBS installs)."
}

Write-Host ''
Write-Host 'Installed successfully!'
Write-Host "  OpenXR Layer : $dstManifest"
Write-Host "  OBS Plugin   : $dstPluginDir"
Write-Host 'Open OBS Studio -> Add Source -> OpenXR Mirror Capture (Lite).'
