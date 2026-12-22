# OpenXR OBS Mirror (Lite)

A lean, privacy-first **OpenXR-only** **PCVR** capture layer and OBS Studio plugin for Windows (Direct3D 11 & Direct3D 12), built and tested for **Virtual Desktop (VDXR)** (wireless PCVR streaming to headsets such as Meta Quest or Pico). Because it is a standard OpenXR API layer, it should also work with other Windows PCVR OpenXR runtimes (Meta Link OpenXR, SteamVR OpenXR, PimaxXR), though those are currently untested.

This is a stripped-down fork of [elliotttate/OpenXR-Layer-OBSMirror](https://github.com/elliotttate/OpenXR-Layer-OBSMirror) (MIT). If you want a WinUI desktop Control Center, recording-only FOV overscan, or automatic SteamVR/OpenVR fallback for legacy non-OpenXR games, use upstream instead.

## Features
- **Zero bloat, zero network:** No companion Control Center app, no auto-updater, no log uploader, no registry polling, and no OpenVR dependency. Neither DLL imports any networking library.
- **Single OBS source (`OpenXR Mirror Capture (Lite)`):**
  - **Eye selection:** Left eye, Right eye, or Both eyes (stitched 2D wide view with Overlap, Seam Blend Width, and Seam Blend Position sliders).
  - **Pose-driven camera smoothing:** Smooths head shake/jitter directly from OpenXR poses (0–100%) inside a configurable crop margin (0–25%, default 8%) with snap-turn detection and zero optical-flow overhead.
  - **Fill recording canvas:** Automatically crops a near-square VR eye view to match your 16:9 OBS canvas, plus manual edge crop sliders.
  - **Live VR overlay toggle:** **Show VR overlays (quad layers)** checkbox directly inside OBS source properties (defaults to **off** for clean gameplay footage).
  - **Alternate-Eye Rendering (AER) support:** Detects alternating-eye VR mods and pins to one eye cleanly.

## Practical Use Cases
- **Clean 16:9 PCVR gameplay recording over Virtual Desktop (VDXR):** Captures uncompressed PC-side eye frames straight from your GPU (before wireless video compression to your headset) with **Fill recording canvas** and pose-driven smoothing to remove head jitter without optical-flow CPU/GPU cost.
- **PCVR sim racing, flight sims, and modded VR setups:** Coexists safely with other OpenXR layers (such as OpenKneeboard or OpenXR Toolkit) commonly used in PCVR sims and VR mods—installation never wipes existing `ApiLayers\Implicit` registry entries, and BGRA overlays won't black-screen an RGBA game capture.
- **On-the-fly overlay control:** Keep **Show VR overlays (quad layers)** off by default for uncluttered gameplay recordings, or toggle it on live inside OBS when you want in-headset menus or HUD overlays captured.
- **Wider 2D framing without GPU overscan:** Switch to **Both eyes (stitched 2D)** and adjust Overlap and Seam Blend sliders live to get a wider horizontal view than a single eye without asking the game to render extra pixels.
- **Alternate-Eye Rendering (AER) VR mods:** Automatically detects alternating-eye submissions and pins to one eye to prevent side-to-side shudder.

## Meaningful Differences From Upstream
This fork is based on [elliotttate/OpenXR-Layer-OBSMirror](https://github.com/elliotttate/OpenXR-Layer-OBSMirror) (`v0.3.0-beta.15`, MIT).

**Removed:**
- **WinUI 3 Control Center:** Removes the desktop companion app, automatic GitHub release update checks, `filebin.net` diagnostic log uploads, and the .NET/WinUI footprint.
- **SteamVR / OpenVR fallback:** Removes `openvr_api.dll` and OpenVR compositor capture; this fork is strictly OpenXR-only.
- **Recording-only FOV overscan:** Removes FOV widening and headset cropping so the layer never modifies the game's FOV or recommended render resolution.
- **Registry polling & heavy build dependencies:** Removes `HKCU\Software\OpenXR-OBSMirror` polling, NuGet packages (`fmt`, `WIL`), `OpenXR-MixedReality`, and Python dispatch codegen in favor of a self-contained C++17 CMake build.

**Fixed & Changed:**
- **Safe OpenXR layer installer:** Guards `HKCU\Software\Khronos\OpenXR\1\ApiLayers\Implicit` with `Test-Path` instead of `New-Item -Force` (which wipes other registered layers), and always writes the manifest as plain UTF-8 without a BOM.
- **Quad-layer black-screen & eye-FOV fixes:** Stops BGRA quad overlays from tearing down and rebuilding an RGBA game's mirror ring every frame, draws quads using the active mirrored eye's FOV instead of always eye 0, and honors `XrCompositionLayerQuad.eyeVisibility`.
- **Spec-compliant D3D12 resource barriers:** Explicitly transitions D3D12 color-attachment swapchain images (`RENDER_TARGET -> COPY_SOURCE -> RENDER_TARGET`) around `CopyTextureRegion`.
- **OBS-native controls:** Moves the quad-layer visibility toggle directly into OBS source properties (default **off**) and removes the left/right crop slider flip when switching eyes.
- **Isolated identifiers:** Uses its own layer name, shared-memory surface (`OpenXRObsMirrorLiteSurface`), and OBS source ID so it will not collide with an existing upstream installation.

*Stick with upstream if you want recording-only FOV overscan, automatic SteamVR/OpenVR fallback for non-OpenXR titles, or a GUI Control Center with live preview.*

## Compatibility
- **Platform:** Windows 10 / 11 (64-bit) **PCVR**
- **OBS Studio:** Targets OBS 30.2+ (built against the OBS 30.2.3 `libobs` ABI baseline; tested on OBS 33.0.3)
- **VR Runtimes:** Tested on **Virtual Desktop (VDXR)**; other Windows OpenXR runtimes (Meta Link, SteamVR OpenXR, PimaxXR) should work but are untested
- **Graphics APIs:** Direct3D 12 (tested) and Direct3D 11 (inherited from upstream, untested in this fork)

## Known Limitations & Caveats
- **PCVR only (no standalone headset capture):** Captures Windows PCVR games running on your PC through OpenXR. It does not capture standalone apps running natively on a headset.
- **OpenXR-only (no OpenVR fallback):** Legacy VR games that run exclusively through OpenVR / SteamVR and do not use OpenXR will not be captured.
- **Graphics APIs & HDR:** Tested on **Direct3D 12**; **Direct3D 11** is inherited from upstream and untested in this fork. **Vulkan** OpenXR apps and **>10-bit-per-channel HDR** swapchains (such as 16-bit float) are not supported.
- **VR runtimes:** Built and tested on **Virtual Desktop (VDXR)**. Other Windows OpenXR runtimes (Meta Link, SteamVR OpenXR, PimaxXR) should work as standard OpenXR layers, but are currently untested.
- **VR overlays (quad layers):**
  - Captures GPU-rendered OpenXR quad overlays (such as in-game floating menus/HUDs and D3D OpenXR layers like OpenKneeboard). Overlays that upload static textures without `COLOR_ATTACHMENT` usage—as well as headset/runtime overlays like the Virtual Desktop performance overlay or Quest OS menus—are not captured.
  - Overlays align accurately in **Left eye** / **Right eye** modes, but may shift horizontally in **Both eyes (stitched 2D)** mode.
- **Same-GPU requirement:** Shared Direct3D 11 textures cannot cross GPU adapters. On multi-GPU desktops or gaming laptops, OBS Studio and the VR game must run on the same GPU.
- **Camera smoothing crop & snap turns:** Smoothing pans inside your **Smoothing crop margin** (default `8%`), which slightly zooms the captured image. Fast head turns (>25°) or teleports (>0.5 m) intentionally snap to prevent black edges.
- **Separate non-admin Windows accounts:** `Install.ps1` registers the OpenXR layer under the current user's `%LOCALAPPDATA%` and `HKCU` while copying the OBS plugin to `C:\ProgramData\obs-studio\plugins`. If you game on a non-admin Windows account and UAC elevates as a *different* Administrator account, copy `obs-plugin\win-openxr-mirror-lite` to `C:\ProgramData\obs-studio\plugins` as Admin and register the layer under your gaming account.

## Installation (From Release Zip)
1. Close **OBS Studio** and any running VR games.
2. Download and extract `OpenXR-OBS-Mirror-Lite-vX.Y.Z-win64.zip` from [Releases](https://github.com/RaymondLuxuryYacht-RLY/OpenXR-OBS-Mirror-Lite/releases).
3. Right-click PowerShell → **Run as Administrator** (needed only to copy the OBS plugin into `C:\ProgramData\obs-studio\plugins`), then run:
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File .\Install.ps1
   ```
   *(For portable OBS installs, copy `obs-plugin\win-openxr-mirror-lite\bin\64bit\win-openxr-mirror-lite.dll` into `<obs>\obs-plugins\64bit\` and `obs-plugin\win-openxr-mirror-lite\data\*` into `<obs>\data\obs-plugins\win-openxr-mirror-lite\` instead of using `-ObsPluginDir`.)*
4. Open **OBS Studio** → **Sources** → **+** → **OpenXR Mirror Capture (Lite)**.

### Uninstall
Close OBS Studio and run PowerShell **as Administrator**:
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\Uninstall.ps1
```
Only this project's registry entry and folders are removed; all other OpenXR layers are left untouched.

## Recommended OBS Settings
- **Single-eye 16:9 gameplay:** Eye = `Right eye` (or `Left eye`), Fill recording canvas = `On`, Camera smoothing = `30–50`, Smoothing crop margin = `8%`, Show VR overlays = `Off`.
- **Stitched wide 2D view:** Eye = `Both eyes (stitched 2D)`, then tune **Eye overlap**, **Eye seam blend width**, and **Eye seam blend position** live while looking at a static scene.

## Troubleshooting
- **Layer diagnostic log:** `%LOCALAPPDATA%\XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.log` (auto-rotates at 5 MB).
- **Blank source on multi-GPU / laptop systems:** Shared D3D11 textures cannot cross GPU adapters. Make sure OBS Studio runs on the same GPU as your VR game (Windows Settings → System → Display → Graphics).
- **Source not listed in OBS:** Verify `C:\ProgramData\obs-studio\plugins\win-openxr-mirror-lite\bin\64bit\win-openxr-mirror-lite.dll` exists and restart OBS.
- **Temporarily bypass the layer (troubleshooting or per-game exclusion):** You do **not** need to disable the layer when you aren't recording—it automatically idles when OBS is closed. However, if a specific VR game crashes on startup or conflicts with another OpenXR layer, you can skip loading this layer for that app without uninstalling by setting `DISABLE_XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite=1` (for example, in Steam Launch Options: `cmd /c "set DISABLE_XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite=1 && %command%"`).

## Building From Source
Requires **Visual Studio 2022 or newer** (or Build Tools with C++ x64 workload), **CMake 3.24+**, and `curl.exe` / `tar`.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\Build.ps1 -PackageZip -Version v0.1.0
```

`Build.ps1` automatically downloads Khronos OpenXR headers and OBS Studio 30.2.3 `libobs` headers/`obs.dll` into gitignored `build\deps\`, builds both Release x64 DLLs with `/Brepro` and `/PDBALTPATH:%_PDB%`, runs automated export/import/BOM/path-scrub checks, and packages `dist\OpenXR-OBS-Mirror-Lite-v0.1.0-win64.zip` + `dist\SHA256SUMS.txt`.

## License & Attribution
Source code and the OpenXR API layer are MIT-licensed (see [LICENSE](LICENSE) and [THIRD_PARTY.md](THIRD_PARTY.md)). The compiled OBS plugin binary (`win-openxr-mirror-lite.dll`) dynamically links OBS Studio's GPL-2.0 `libobs` and is distributed under GPL-2.0-compatible terms. Built upon the work of Matthieu Bucchianeri, Jabbah, Keijo Ruotsalainen, and Elliott Tate.
