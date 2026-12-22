[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug', 'RelWithDebInfo')]
    [string]$Configuration = 'Release',

    # Pinned Khronos OpenXR-SDK release tag for reproducible header fetches.
    [string]$OpenXRVersion = 'release-1.1.65',

    # OBS Studio ABI baseline (30.2.3 is forward-compatible across OBS 30.2, 31, 32, and 33).
    [string]$ObsVersion = '30.2.3',

    # Optional: link against an already-installed OBS obs.dll instead of downloading the OBS release zip.
    [string]$OBSInstallPath = '',

    # Release version string used for packaging (e.g. v0.1.0).
    [string]$Version = 'dev',

    # Build a ready-to-distribute portable zip + SHA256SUMS.txt under dist\.
    [switch]$PackageZip
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $repoRoot 'build'
$depsDir = Join-Path $buildDir 'deps'
$importDir = Join-Path $buildDir 'import'
New-Item -ItemType Directory -Path $depsDir, $importDir -Force | Out-Null

# ---------------------------------------------------------------------------
# 1. Fetch Khronos OpenXR headers (cached under build\deps\openxr)
# ---------------------------------------------------------------------------
$openxrInclude = Join-Path $depsDir 'openxr\include'
if (-not (Test-Path -LiteralPath (Join-Path $openxrInclude 'openxr\openxr.h') -PathType Leaf)) {
    Write-Host "Fetching Khronos OpenXR headers ($OpenXRVersion)..."
    $xrTar = Join-Path $depsDir "openxr-sdk-$OpenXRVersion.tar.gz"
    $xrTmp = Join-Path $depsDir 'tmp-openxr'
    New-Item -ItemType Directory -Path $xrTmp, (Join-Path $openxrInclude 'openxr') -Force | Out-Null
    & curl.exe -fsSL -A 'Mozilla/5.0' "https://github.com/KhronosGroup/OpenXR-SDK/archive/refs/tags/$OpenXRVersion.tar.gz" -o $xrTar
    if ($LASTEXITCODE -ne 0) { throw "Failed to download OpenXR-SDK $OpenXRVersion headers (exit $LASTEXITCODE)." }
    & tar -xzf $xrTar -C $xrTmp
    $xrRoot = (Get-ChildItem -LiteralPath $xrTmp -Directory)[0].FullName
    Copy-Item -Path (Join-Path $xrRoot 'include\openxr\*.h') -Destination (Join-Path $openxrInclude 'openxr') -Force
    Remove-Item -LiteralPath $xrTar, $xrTmp -Recurse -Force
}

# ---------------------------------------------------------------------------
# 2. Fetch OBS libobs headers (cached under build\deps\obs-$ObsVersion)
# ---------------------------------------------------------------------------
$obsSrcDir = Join-Path $depsDir "obs-$ObsVersion"
if (-not (Test-Path -LiteralPath (Join-Path $obsSrcDir 'libobs\obs-module.h') -PathType Leaf)) {
    Write-Host "Fetching OBS Studio $ObsVersion libobs headers..."
    $obsTar = Join-Path $depsDir "obs-$ObsVersion.tar.gz"
    $obsTmp = Join-Path $depsDir "tmp-obs-$ObsVersion"
    New-Item -ItemType Directory -Path $obsTmp, (Join-Path $obsSrcDir 'libobs') -Force | Out-Null
    & curl.exe -fsSL -A 'Mozilla/5.0' "https://github.com/obsproject/obs-studio/archive/refs/tags/$ObsVersion.tar.gz" -o $obsTar
    if ($LASTEXITCODE -ne 0) { throw "Failed to download OBS $ObsVersion headers (exit $LASTEXITCODE)." }
    & tar -xzf $obsTar -C $obsTmp
    $obsRoot = (Get-ChildItem -LiteralPath $obsTmp -Directory)[0].FullName
    $libobsRoot = Join-Path $obsRoot 'libobs'
    Get-ChildItem -LiteralPath $libobsRoot -Recurse -Include *.h, obsconfig.h.in | ForEach-Object {
        $rel = $_.FullName.Substring($libobsRoot.Length + 1)
        $dest = Join-Path (Join-Path $obsSrcDir 'libobs') $rel
        New-Item -ItemType Directory -Path (Split-Path -Parent $dest) -Force | Out-Null
        Copy-Item -LiteralPath $_.FullName -Destination $dest -Force
    }
    Remove-Item -LiteralPath $obsTar, $obsTmp -Recurse -Force
}

# ---------------------------------------------------------------------------
# 3. Obtain obs.dll for import library generation
# ---------------------------------------------------------------------------
if ($OBSInstallPath) {
    $obsDll = Join-Path $OBSInstallPath 'bin\64bit\obs.dll'
    if (-not (Test-Path -LiteralPath $obsDll -PathType Leaf)) {
        throw "obs.dll not found under $OBSInstallPath"
    }
} else {
    $obsDll = Join-Path $depsDir "obs-$ObsVersion-bin\obs.dll"
    if (-not (Test-Path -LiteralPath $obsDll -PathType Leaf)) {
        Write-Host "Fetching OBS Studio $ObsVersion obs.dll for import library generation..."
        $obsZip = Join-Path $depsDir "OBS-Studio-$ObsVersion-Windows.zip"
        $zipUrl = "https://github.com/obsproject/obs-studio/releases/download/$ObsVersion/OBS-Studio-$ObsVersion-Windows.zip"
        & curl.exe -fsSL -A 'Mozilla/5.0' $zipUrl -o $obsZip
        if ($LASTEXITCODE -ne 0) { throw "Failed to download OBS $ObsVersion Windows zip (exit $LASTEXITCODE)." }
        New-Item -ItemType Directory -Path (Split-Path -Parent $obsDll) -Force | Out-Null
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $archive = [System.IO.Compression.ZipFile]::OpenRead($obsZip)
        try {
            $entry = $archive.Entries | Where-Object { $_.FullName -ieq 'bin/64bit/obs.dll' } | Select-Object -First 1
            if (-not $entry) { throw "bin/64bit/obs.dll not found inside $obsZip" }
            [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $obsDll, $true)
        } finally {
            $archive.Dispose()
        }
        Remove-Item -LiteralPath $obsZip -Force
    }
}

# ---------------------------------------------------------------------------
# 4. Locate MSVC tools (VS 2022 or newer) and generate obs.lib from obs.dll
# ---------------------------------------------------------------------------
$vsPath = $null
$vsMajor = 17
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
    $vsPath = (& $vswhere -latest -version '[17.0,)' -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1)
    $vsVer = (& $vswhere -latest -version '[17.0,)' -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion | Select-Object -First 1)
    if ($vsVer -and $vsVer -match '^(\d+)\.') {
        $vsMajor = [int]$Matches[1]
    }
}
if (-not $vsPath -and (Test-Path -LiteralPath 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools')) {
    $vsPath = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools'
    $vsMajor = 17
}
if (-not $vsPath) { throw 'Visual Studio 2022 (or newer) C++ Build Tools were not found.' }

$toolsVersion = (Get-Content -Raw -LiteralPath (Join-Path $vsPath 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt')).Trim()
$toolBin = Join-Path $vsPath "VC\Tools\MSVC\$toolsVersion\bin\Hostx64\x64"
$dumpbin = Join-Path $toolBin 'dumpbin.exe'
$libExe = Join-Path $toolBin 'lib.exe'

$defPath = Join-Path $importDir 'obs.def'
$libPath = Join-Path $importDir 'obs.lib'
Write-Host "Generating obs.lib from $obsDll..."
$exports = & $dumpbin /exports $obsDll
$exportNames = $exports | ForEach-Object {
    if ($_ -match '^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]+\s+(\S+)') { $Matches[1] }
}
if (-not $exportNames) { throw "No exports found in $obsDll" }
@('LIBRARY obs.dll', 'EXPORTS') + ($exportNames | ForEach-Object { "    $_" }) |
    Set-Content -Encoding ascii -LiteralPath $defPath
& $libExe /nologo "/def:$defPath" /machine:x64 "/out:$libPath"
if ($LASTEXITCODE -ne 0) { throw "lib.exe failed (exit $LASTEXITCODE)." }

# ---------------------------------------------------------------------------
# 5. Configure and build with CMake
# ---------------------------------------------------------------------------
$cmakeHelp = (& cmake --help) -join "`n"
$cmakeGenArgs = if ($vsMajor -eq 18 -and $cmakeHelp -match 'Visual Studio 18 2026') {
    @('-G', 'Visual Studio 18 2026', '-A', 'x64')
} elseif ($vsMajor -eq 17 -and $cmakeHelp -match 'Visual Studio 17 2022') {
    @('-G', 'Visual Studio 17 2022', '-A', 'x64')
} else {
    @('-A', 'x64')
}
Write-Host "Configuring CMake (Visual Studio $vsMajor, x64)..."
& cmake -S $repoRoot -B $buildDir @cmakeGenArgs `
    "-DOPENXR_INCLUDE_DIR=$openxrInclude" `
    "-DOBS_SOURCE_DIR=$obsSrcDir" `
    "-DOBS_IMPORT_LIBRARY=$libPath"
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed (exit $LASTEXITCODE)." }

Write-Host "Building ($Configuration x64)..."
& cmake --build $buildDir --config $Configuration --parallel
if ($LASTEXITCODE -ne 0) { throw "CMake build failed (exit $LASTEXITCODE)." }

$builtLayer = Join-Path $buildDir "$Configuration\XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.dll"
$builtPlugin = Join-Path $buildDir "$Configuration\win-openxr-mirror-lite.dll"
foreach ($f in @($builtLayer, $builtPlugin)) {
    if (-not (Test-Path -LiteralPath $f -PathType Leaf)) { throw "Expected build output missing: $f" }
}

# ---------------------------------------------------------------------------
# 6. Stage dist\ and run automated safety/integrity checks
# ---------------------------------------------------------------------------
$distDir = Join-Path $repoRoot 'dist'
$distLayerDir = Join-Path $distDir 'layer'
$distPluginBin = Join-Path $distDir 'obs-plugin\win-openxr-mirror-lite\bin\64bit'
$distPluginData = Join-Path $distDir 'obs-plugin\win-openxr-mirror-lite\data'
New-Item -ItemType Directory -Path $distLayerDir, $distPluginBin, (Join-Path $distPluginData 'locale') -Force | Out-Null

$outLayer = Join-Path $distLayerDir 'XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.dll'
$outManifest = Join-Path $distLayerDir 'XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.json'
$outPlugin = Join-Path $distPluginBin 'win-openxr-mirror-lite.dll'

Copy-Item -LiteralPath $builtLayer -Destination $outLayer -Force
$manifestText = Get-Content -Raw -LiteralPath (Join-Path $repoRoot 'layer\XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.json')
[System.IO.File]::WriteAllText($outManifest, $manifestText, [System.Text.UTF8Encoding]::new($false))

Copy-Item -LiteralPath $builtPlugin -Destination $outPlugin -Force
Copy-Item -LiteralPath (Join-Path $repoRoot 'obs-plugin\data\locale\en-US.ini') `
    -Destination (Join-Path $distPluginData 'locale\en-US.ini') -Force
Copy-Item -LiteralPath (Join-Path $repoRoot 'obs-plugin\data\win_openxr_mirror_lite-presets.ini') `
    -Destination (Join-Path $distPluginData 'win_openxr_mirror_lite-presets.ini') -Force

# Automated verification checks
$manifestBytes = [System.IO.File]::ReadAllBytes($outManifest)
if ($manifestBytes.Length -ge 3 -and $manifestBytes[0] -eq 0xEF -and $manifestBytes[1] -eq 0xBB -and $manifestBytes[2] -eq 0xBF) {
    throw "Manifest has a UTF-8 BOM!"
}
$null = Get-Content -Raw -LiteralPath $outManifest | ConvertFrom-Json

$layerExports = (& $dumpbin /exports $outLayer) -join "`n"
if ($layerExports -notmatch 'xrNegotiateLoaderApiLayerInterface') {
    throw "Layer DLL missing xrNegotiateLoaderApiLayerInterface export!"
}
$pluginExports = (& $dumpbin /exports $outPlugin) -join "`n"
if ($pluginExports -notmatch 'obs_module_load') {
    throw "Plugin DLL missing obs_module_load export!"
}

$forbiddenImports = 'winhttp|wininet|ws2_32|wsock32|urlmon|openvr_api'
foreach ($dll in @($outLayer, $outPlugin)) {
    $deps = (& $dumpbin /dependents $dll) -join "`n"
    if ($deps -match $forbiddenImports) {
        throw "Forbidden DLL import detected in ${dll}: $($Matches[0])"
    }
    $rawBytes = [System.IO.File]::ReadAllBytes($dll)
    $ascii = [System.Text.Encoding]::ASCII.GetString($rawBytes)
    $utf16 = [System.Text.Encoding]::Unicode.GetString($rawBytes)
    if ($ascii -match '(?i)C:\\Users\\' -or $utf16 -match '(?i)C:\\Users\\') {
        throw "Local user path string detected inside built binary: $dll"
    }
}

$layerHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $outLayer).Hash
$pluginHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $outPlugin).Hash
Write-Host ""
Write-Host "Build & verification succeeded (OBS $ObsVersion ABI baseline)!"
Write-Host "  Layer DLL : $outLayer  SHA256=$layerHash"
Write-Host "  Plugin DLL: $outPlugin  SHA256=$pluginHash"

# ---------------------------------------------------------------------------
# 7. Optional release zip + SHA256SUMS.txt
# ---------------------------------------------------------------------------
if ($PackageZip) {
    $stageDir = Join-Path $buildDir "stage-$Version"
    if (Test-Path -LiteralPath $stageDir) { Remove-Item -LiteralPath $stageDir -Recurse -Force }
    New-Item -ItemType Directory -Path $stageDir -Force | Out-Null

    Copy-Item -LiteralPath $distLayerDir -Destination (Join-Path $stageDir 'layer') -Recurse -Force
    Copy-Item -LiteralPath (Join-Path $distDir 'obs-plugin') -Destination (Join-Path $stageDir 'obs-plugin') -Recurse -Force
    Copy-Item -LiteralPath (Join-Path $repoRoot 'scripts\Install.ps1') -Destination $stageDir -Force
    Copy-Item -LiteralPath (Join-Path $repoRoot 'scripts\Uninstall.ps1') -Destination $stageDir -Force
    Copy-Item -LiteralPath (Join-Path $repoRoot 'README.md') -Destination $stageDir -Force
    Copy-Item -LiteralPath (Join-Path $repoRoot 'LICENSE') -Destination $stageDir -Force
    Copy-Item -LiteralPath (Join-Path $repoRoot 'THIRD_PARTY.md') -Destination $stageDir -Force

    $zipName = "OpenXR-OBS-Mirror-Lite-$Version-win64.zip"
    $zipPath = Join-Path $distDir $zipName
    if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
    Compress-Archive -Path (Join-Path $stageDir '*') -DestinationPath $zipPath -CompressionLevel Optimal
    $zipHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash

    $sumsPath = Join-Path $distDir 'SHA256SUMS.txt'
    $sums = @(
        "$zipHash  $zipName"
        "$layerHash  layer/XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.dll"
        "$pluginHash  obs-plugin/win-openxr-mirror-lite/bin/64bit/win-openxr-mirror-lite.dll"
    ) -join "`n"
    [System.IO.File]::WriteAllText($sumsPath, $sums + "`n", [System.Text.UTF8Encoding]::new($false))
    Write-Host "  Release Zip: $zipPath  SHA256=$zipHash"
    Write-Host "  Checksums  : $sumsPath"
}
