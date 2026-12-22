# Third-Party Notices & Lineage

## Upstream Lineage
This project is a lean, OpenXR-only fork of [elliotttate/OpenXR-Layer-OBSMirror](https://github.com/elliotttate/OpenXR-Layer-OBSMirror) (MIT License), which builds upon:
- [Jabbah/OpenXR-Layer-OBSMirror](https://github.com/Jabbah/OpenXR-Layer-OBSMirror) (MIT License)
- [mbucchia/OpenXR-ApiLayer-Template](https://github.com/mbucchia/OpenXR-ApiLayer-Template) by Matthieu Bucchianeri (MIT License)
- OpenVR Input Plugin for OBS by Keijo "Kegetys" Ruotsalainen (GPL-2.0 / MIT-derived OBS plugin structure)

## Build-Time Dependencies (Fetched During Build, Not Committed)
1. **Khronos OpenXR SDK Headers** (`KhronosGroup/OpenXR-SDK`) — Apache-2.0 License.
2. **OBS Studio `libobs` Headers & Import Definitions** (`obsproject/obs-studio`, v30.2.3 ABI baseline) — GNU General Public License v2.0 (GPL-2.0).
   - Because `win-openxr-mirror-lite.dll` dynamically links against OBS Studio's `obs.dll` (`libobs`), the compiled OBS plugin binary is distributed under GPL-2.0-compatible terms; the OpenXR API layer (`XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.dll`) is independent and remains MIT-licensed.
