[CmdletBinding()]
param(
    [string]$ObsPluginDir = 'C:\ProgramData\obs-studio\plugins'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$obsProc = @(Get-Process -Name 'obs64' -ErrorAction SilentlyContinue)
if ($obsProc.Count -gt 0) {
    throw 'OBS Studio (obs64.exe) is currently running. Please close OBS Studio first.'
}

$manifestPath = Join-Path $env:LOCALAPPDATA 'OpenXRObsMirrorLite\layer\XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.json'
$regPath = 'HKCU:\Software\Khronos\OpenXR\1\ApiLayers\Implicit'

if (Test-Path -LiteralPath $regPath) {
    $props = (Get-ItemProperty -LiteralPath $regPath).PSObject.Properties |
        Where-Object { -not $_.Name.StartsWith('PS') -and $_.Name -eq $manifestPath }
    if ($props) {
        Remove-ItemProperty -LiteralPath $regPath -Name $manifestPath -Force
        Write-Host "Removed OpenXR layer registry entry: $manifestPath"
    }
}

$layerRoot = Join-Path $env:LOCALAPPDATA 'OpenXRObsMirrorLite\layer'
if (Test-Path -LiteralPath $layerRoot) {
    Remove-Item -LiteralPath $layerRoot -Recurse -Force
    Write-Host "Removed layer folder: $layerRoot"
}

$pluginDir = Join-Path $ObsPluginDir 'win-openxr-mirror-lite'
if (Test-Path -LiteralPath $pluginDir) {
    try {
        Remove-Item -LiteralPath $pluginDir -Recurse -Force
        Write-Host "Removed OBS plugin folder: $pluginDir"
    } catch [System.UnauthorizedAccessException] {
        throw "Permission denied removing '$pluginDir'. Re-run PowerShell as Administrator."
    }
}

Write-Host 'Uninstall complete. Other OpenXR layers were left untouched.'
