// MIT License
// Lean OpenXR Mirror Capture (Lite) input plugin for OBS Studio.
// Based on OpenXR-Layer-OBSMirror (Jabbah / Elliott Tate) and Kegetys's OpenVR OBS plugin.

#define _CRT_SECURE_NO_WARNINGS
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include <obs-module.h>
#include <graphics/image-file.h>
#include <util/platform.h>
#include <util/dstr.h>

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <new>
#include <vector>

#include "dxgi_format_info.h"
#include "obs_mirror_ipc.h"

using Microsoft::WRL::ComPtr;
using obs_mirror_ipc::DxgiFormatInfo;
using obs_mirror_ipc::GetFormatInfo;
using obs_mirror_ipc::kMirrorTextureCount;

#define blog(log_level, message, ...) blog(log_level, "[win_openxr_mirror_lite] " message, ##__VA_ARGS__)
#define info(message, ...) blog(LOG_INFO, "[%s] " message, obs_source_get_name(context->source), ##__VA_ARGS__)
#define warn(message, ...) blog(LOG_WARNING, "[%s] " message, obs_source_get_name(context->source), ##__VA_ARGS__)

static const char* const kPluginVersion = "0.1.0";

struct crop {
    double top;
    double left;
    double bottom;
    double right;
};

struct croppreset {
    char name[128];
    crop crop;
};

static std::vector<croppreset> croppresets;

struct win_openxr_mirror_lite {
    obs_source_t* source = nullptr;
    HANDLE map_file = nullptr;
    obs_mirror_ipc::MirrorSurfaceData* surface = nullptr;
    obs_mirror_ipc::MirrorDiagnostics* diag = nullptr;
    std::uint64_t shared_handle = 0;
    std::uint32_t surface_generation = 0;

    int connect_stage = -1;
    ULONGLONG stage_log_tick = 0;
    LUID adapter_luid{};

    std::uint32_t last_index = 0;
    ULONGLONG last_index_tick = 0;
    std::uint32_t heartbeat_baseline = 0;
    bool stall_warned = false;
    ULONGLONG last_adapter_mismatch_log_tick = 0;

    int captureeye = 1; // 0 = left, 1 = right, 2 = both stitched
    bool mirror_quads = false;
    int croppreset = 0;
    crop crop{};

    bool fill_canvas = true;
    uint32_t canvas_width = 0;
    uint32_t canvas_height = 0;

    float blend = 50.0f;
    float blendPos = 50.0f;
    float overlap = 50.0f;
    float smoothing = 0.0f;
    float smoothCrop = 8.0f;

    gs_texture_t* texture = nullptr;
    ComPtr<ID3D11Device> dev11;
    ComPtr<ID3D11DeviceContext> ctx11;
    std::vector<ComPtr<ID3D11Texture2D>> mirror_textures;
    ComPtr<ID3D11Texture2D> texCrop;

    ULONGLONG lastCheckTick = 0;

    unsigned int device_width = 0;
    unsigned int device_height = 0;
    unsigned int x = 0;
    unsigned int y = 0;
    unsigned int width = 100;
    unsigned int height = 100;

    bool initialized = false;
    bool active = false;
};

enum connect_stage_t {
    STAGE_NO_MAPPING = 0,
    STAGE_MAPPING_FAILED,
    STAGE_WAITING_HANDLES,
    STAGE_INIT_FAILED,
    STAGE_CONNECTED,
};

static bool should_log_stage(win_openxr_mirror_lite* context, int stage) {
    const ULONGLONG now = GetTickCount64();
    if (context->connect_stage != stage) {
        context->connect_stage = stage;
        context->stage_log_tick = now;
        return true;
    }
    if (stage != STAGE_CONNECTED && now - context->stage_log_tick >= 30000) {
        context->stage_log_tick = now;
        return true;
    }
    return false;
}

static void warn_on_adapter_mismatch(win_openxr_mirror_lite* context) {
    if (!context->diag || context->diag->layerMagic != obs_mirror_ipc::kDiagnosticsMagic)
        return;

    const bool obs_luid_known = context->adapter_luid.LowPart != 0 || context->adapter_luid.HighPart != 0;
    const bool layer_luid_known =
        context->diag->layerAdapterLuidLow != 0 || context->diag->layerAdapterLuidHigh != 0;
    if (obs_luid_known && layer_luid_known &&
        (context->diag->layerAdapterLuidLow != static_cast<std::uint32_t>(context->adapter_luid.LowPart) ||
         context->diag->layerAdapterLuidHigh != context->adapter_luid.HighPart)) {
        const ULONGLONG now = GetTickCount64();
        if (context->last_adapter_mismatch_log_tick != 0 &&
            now - context->last_adapter_mismatch_log_tick < 30000)
            return;
        context->last_adapter_mismatch_log_tick = now;
        warn("GPU MISMATCH: OBS renders on LUID %08lX:%08lX but the VR game mirror is on %08X:%08X",
             static_cast<unsigned long>(context->adapter_luid.HighPart),
             static_cast<unsigned long>(context->adapter_luid.LowPart),
             context->diag->layerAdapterLuidHigh,
             context->diag->layerAdapterLuidLow);
    }
}

static void publish_live_settings(win_openxr_mirror_lite* context) {
    if (!context->surface)
        return;
    context->surface->eyeIndex.store(static_cast<std::uint32_t>(context->captureeye), std::memory_order_relaxed);
    context->surface->mirrorQuadLayers.store(context->mirror_quads ? 1u : 0u, std::memory_order_relaxed);
    context->surface->blend.store(context->blend, std::memory_order_relaxed);
    context->surface->blendPos.store(context->blendPos, std::memory_order_relaxed);
    context->surface->overlap.store(context->overlap, std::memory_order_relaxed);
    context->surface->smoothing.store(context->smoothing, std::memory_order_relaxed);
    context->surface->smoothCrop.store(context->smoothCrop, std::memory_order_relaxed);
}

static void win_openxr_mirror_lite_deinit(void* data) {
    auto* context = static_cast<win_openxr_mirror_lite*>(data);
    context->initialized = false;

    if (context->texture) {
        obs_enter_graphics();
        gs_texture_destroy(context->texture);
        obs_leave_graphics();
        context->texture = nullptr;
    }

    context->texCrop.Reset();
    context->mirror_textures.clear();
    context->ctx11.Reset();
    context->dev11.Reset();

    context->device_width = 0;
    context->device_height = 0;
    context->shared_handle = 0;
    context->surface_generation = 0;

    if (context->surface) {
        if (context->diag)
            context->diag->pluginMagic = 0;
        UnmapViewOfFile(context->surface);
        context->surface = nullptr;
    }
    context->diag = nullptr;
    if (context->map_file) {
        CloseHandle(context->map_file);
        context->map_file = nullptr;
    }
}

static void win_openxr_mirror_lite_init(void* data, bool forced = false) {
    auto* context = static_cast<win_openxr_mirror_lite*>(data);
    if (context->initialized)
        return;

    if (!forced && GetTickCount64() - context->lastCheckTick < 1000)
        return;

    win_openxr_mirror_lite_deinit(data);
    context->lastCheckTick = GetTickCount64();

    context->map_file =
        OpenFileMappingW(FILE_MAP_WRITE | FILE_MAP_READ, FALSE, obs_mirror_ipc::kSharedMemoryName);
    if (!context->map_file) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) {
            if (should_log_stage(context, STAGE_NO_MAPPING))
                info("waiting for a VR application: shared surface '%ls' not found yet",
                     obs_mirror_ipc::kSharedMemoryName);
        } else if (should_log_stage(context, STAGE_MAPPING_FAILED)) {
            warn("could not open mirror shared surface (error %lu)", err);
        }
        return;
    }

    context->surface = static_cast<obs_mirror_ipc::MirrorSurfaceData*>(
        MapViewOfFile(context->map_file, FILE_MAP_WRITE | FILE_MAP_READ, 0, 0, sizeof(obs_mirror_ipc::MirrorSurfaceData)));
    if (!context->surface) {
        warn("could not map mirror shared surface (error %lu)", GetLastError());
        CloseHandle(context->map_file);
        context->map_file = nullptr;
        return;
    }

    context->diag = &context->surface->diagnostics;
    context->diag->pluginDiagVersion = obs_mirror_ipc::kDiagnosticsVersion;
    context->diag->pluginPid = GetCurrentProcessId();
    strncpy_s(context->diag->pluginVersionString, kPluginVersion, _TRUNCATE);
    context->diag->pluginMagic = obs_mirror_ipc::kDiagnosticsMagic;

    publish_live_settings(context);

    obs_enter_graphics();
    if (gs_get_device_type() == GS_DEVICE_DIRECT3D_11) {
        context->dev11 = static_cast<ID3D11Device*>(gs_get_device_obj());
    }
    obs_leave_graphics();
    if (!context->dev11) {
        warn("OBS is not using a Direct3D 11 graphics device");
        return;
    }
    context->dev11->GetImmediateContext(context->ctx11.ReleaseAndGetAddressOf());
    if (!context->ctx11) {
        warn("could not get OBS D3D11 immediate context");
        return;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    if (SUCCEEDED(context->dev11.As(&dxgiDevice))) {
        ComPtr<IDXGIAdapter> dxgiAdapter;
        DXGI_ADAPTER_DESC adapterDesc{};
        if (SUCCEEDED(dxgiDevice->GetAdapter(dxgiAdapter.ReleaseAndGetAddressOf())) &&
            SUCCEEDED(dxgiAdapter->GetDesc(&adapterDesc))) {
            context->adapter_luid = adapterDesc.AdapterLuid;
            context->diag->pluginAdapterLuidLow = static_cast<std::uint32_t>(adapterDesc.AdapterLuid.LowPart);
            context->diag->pluginAdapterLuidHigh = adapterDesc.AdapterLuid.HighPart;
        }
    }
    warn_on_adapter_mismatch(context);

    context->mirror_textures.clear();
    const std::uint32_t published_generation =
        context->surface->surfaceGeneration.load(std::memory_order_acquire);
    const std::uint64_t published_handle = context->surface->sharedHandle[0];
    if (published_generation == 0 || published_handle == 0) {
        if (should_log_stage(context, STAGE_WAITING_HANDLES)) {
            info("layer connected (app '%s', pid %u) - waiting for mirror textures",
                 context->diag->applicationName[0] ? context->diag->applicationName : "unknown",
                 context->diag->layerPid);
        }
        return;
    }
    MemoryBarrier();

    for (UINT i = 0; i < kMirrorTextureCount; ++i) {
        const std::uint64_t shared_handle = i == 0 ? published_handle : context->surface->sharedHandle[i];
        if (shared_handle == 0) {
            if (should_log_stage(context, STAGE_INIT_FAILED))
                warn("mirror surface handle %u is null", i);
            return;
        }

        ComPtr<IDXGIResource> sharedRes;
        HRESULT hr = context->dev11->OpenSharedResource(
            reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(shared_handle)),
            IID_PPV_ARGS(&sharedRes));
        if (FAILED(hr) || !sharedRes) {
            if (should_log_stage(context, STAGE_INIT_FAILED)) {
                warn("OpenSharedResource failed (0x%08lX) for handle %llu",
                     static_cast<unsigned long>(hr),
                     static_cast<unsigned long long>(shared_handle));
                warn_on_adapter_mismatch(context);
            }
            return;
        }

        ComPtr<ID3D11Texture2D> mirrorTex;
        hr = sharedRes.As(&mirrorTex);
        if (FAILED(hr) || !mirrorTex) {
            if (should_log_stage(context, STAGE_INIT_FAILED))
                warn("shared resource is not a Texture2D (0x%08lX)", static_cast<unsigned long>(hr));
            return;
        }
        context->mirror_textures.push_back(std::move(mirrorTex));
    }
    MemoryBarrier();
    if (context->surface->sharedHandle[0] != published_handle ||
        context->surface->surfaceGeneration.load(std::memory_order_acquire) != published_generation) {
        warn("mirror surface changed during initialization");
        return;
    }
    context->shared_handle = published_handle;
    context->surface_generation = published_generation;

    D3D11_TEXTURE2D_DESC desc{};
    context->mirror_textures[0]->GetDesc(&desc);
    if (desc.Width == 0 || desc.Height == 0) {
        if (should_log_stage(context, STAGE_INIT_FAILED))
            warn("mirror texture dimensions are 0");
        return;
    }
    context->device_width = desc.Width;
    context->device_height = desc.Height;

    const crop& c = context->crop;
    context->x = std::clamp(static_cast<uint32_t>(c.left / 100.0 * desc.Width), 0u, desc.Width - 1);
    context->y = std::clamp(static_cast<uint32_t>(c.top / 100.0 * desc.Height), 0u, desc.Height - 1);
    const unsigned int remainingW = desc.Width - context->x;
    const unsigned int remainingH = desc.Height - context->y;
    desc.Width = remainingW - std::clamp(static_cast<uint32_t>(c.right / 100.0 * remainingW), 0u, remainingW - 1);
    desc.Height = remainingH - std::clamp(static_cast<uint32_t>(c.bottom / 100.0 * remainingH), 0u, remainingH - 1);

    context->width = desc.Width;
    context->height = desc.Height;

    struct obs_video_info ovi = {};
    if (context->fill_canvas && obs_get_video_info(&ovi) && ovi.base_width > 0 && ovi.base_height > 0 &&
        context->width > 0 && context->height > 0) {
        context->canvas_width = ovi.base_width;
        context->canvas_height = ovi.base_height;
        const double target = static_cast<double>(ovi.base_width) / static_cast<double>(ovi.base_height);
        const double current = static_cast<double>(context->width) / static_cast<double>(context->height);
        if (current > target) {
            const unsigned int trimmed = std::max(static_cast<unsigned int>(context->height * target), 1u);
            if (trimmed < context->width) {
                context->x += (context->width - trimmed) / 2;
                context->width = trimmed;
            }
        } else if (current < target) {
            const unsigned int trimmed = std::max(static_cast<unsigned int>(context->width / target), 1u);
            if (trimmed < context->height) {
                context->y += (context->height - trimmed) / 2;
                context->height = trimmed;
            }
        }
        desc.Width = context->width;
        desc.Height = context->height;
    }

    DxgiFormatInfo fmtInfo{};
    if (!GetFormatInfo(desc.Format, fmtInfo)) {
        if (should_log_stage(context, STAGE_INIT_FAILED))
            warn("unsupported DXGI texture format %d", static_cast<int>(desc.Format));
        return;
    }
    desc.Format = fmtInfo.linear;
    HRESULT hr = context->dev11->CreateTexture2D(&desc, nullptr, context->texCrop.ReleaseAndGetAddressOf());
    if (FAILED(hr)) {
        if (should_log_stage(context, STAGE_INIT_FAILED))
            warn("CreateTexture2D failed (0x%08lX) for %ux%u", static_cast<unsigned long>(hr), desc.Width, desc.Height);
        return;
    }

    ComPtr<IDXGIResource> cropRes;
    hr = context->texCrop.As(&cropRes);
    if (FAILED(hr))
        return;

    HANDLE cropHandle = nullptr;
    hr = cropRes->GetSharedHandle(&cropHandle);
    if (FAILED(hr) || !cropHandle)
        return;

    const auto handleVal = reinterpret_cast<std::uintptr_t>(cropHandle);
    if (handleVal > std::numeric_limits<std::uint32_t>::max()) {
        warn("shared crop handle exceeds 32-bit OBS handle API");
        return;
    }

    obs_enter_graphics();
    gs_texture_destroy(context->texture);
    context->texture = gs_texture_open_shared(static_cast<std::uint32_t>(handleVal));
    obs_leave_graphics();
    if (!context->texture) {
        if (should_log_stage(context, STAGE_INIT_FAILED))
            warn("OBS could not open shared crop texture");
        return;
    }

    info("connected to '%s' (pid %u, layer %s): source %ux%u -> output %ux%u (eye=%d, quads=%s)",
         context->diag->applicationName[0] ? context->diag->applicationName : "unknown",
         context->diag->layerPid,
         context->diag->layerVersionString[0] ? context->diag->layerVersionString : "unknown",
         context->device_width,
         context->device_height,
         context->width,
         context->height,
         context->captureeye,
         context->mirror_quads ? "on" : "off");
    should_log_stage(context, STAGE_CONNECTED);

    context->last_index = context->surface->lastProcessedIndex.load();
    context->last_index_tick = GetTickCount64();
    context->heartbeat_baseline = context->diag->layerHeartbeat.load();
    context->stall_warned = false;
    context->initialized = true;
}

static const char* win_openxr_mirror_lite_get_name(void* unused) {
    UNUSED_PARAMETER(unused);
    return obs_module_text("OpenXRMirrorLiteCapture");
}

static void win_openxr_mirror_lite_update(void* data, obs_data_t* settings) {
    auto* context = static_cast<win_openxr_mirror_lite*>(data);
    const int captureeye = std::clamp(static_cast<int>(obs_data_get_int(settings, "captureeye")), 0, 2);

    crop newCrop{};
    newCrop.top = std::clamp(obs_data_get_double(settings, "croptop"), 0.0, 100.0);
    newCrop.bottom = std::clamp(obs_data_get_double(settings, "cropbottom"), 0.0, 100.0);
    newCrop.left = std::clamp(obs_data_get_double(settings, "cropleft"), 0.0, 100.0);
    newCrop.right = std::clamp(obs_data_get_double(settings, "cropright"), 0.0, 100.0);

    const bool fillCanvas = obs_data_get_bool(settings, "fillcanvas");
    const bool needsReinit = captureeye != context->captureeye || fillCanvas != context->fill_canvas ||
                             newCrop.top != context->crop.top || newCrop.left != context->crop.left ||
                             newCrop.bottom != context->crop.bottom || newCrop.right != context->crop.right;

    context->captureeye = captureeye;
    context->crop = newCrop;
    context->fill_canvas = fillCanvas;
    context->mirror_quads = obs_data_get_bool(settings, "mirrorquads");
    context->overlap = static_cast<float>(std::clamp(obs_data_get_double(settings, "eyeoverlap"), 0.0, 100.0));
    context->blend = static_cast<float>(std::clamp(obs_data_get_double(settings, "eyeblend"), 0.0, 100.0));
    context->blendPos = static_cast<float>(std::clamp(obs_data_get_double(settings, "eyeblendpos"), 0.0, 100.0));
    context->smoothing = static_cast<float>(std::clamp(obs_data_get_double(settings, "camerasmoothing"), 0.0, 100.0));
    context->smoothCrop = static_cast<float>(std::clamp(obs_data_get_double(settings, "smoothingcrop"), 0.0, 25.0));

    if (context->initialized && context->surface && !needsReinit) {
        publish_live_settings(context);
        return;
    }

    if (context->initialized) {
        win_openxr_mirror_lite_deinit(data);
        win_openxr_mirror_lite_init(data, true);
    }
}

static void win_openxr_mirror_lite_defaults(obs_data_t* settings) {
    obs_data_set_default_int(settings, "captureeye", 1);
    obs_data_set_default_double(settings, "eyeoverlap", 50.0);
    obs_data_set_default_double(settings, "eyeblend", 50.0);
    obs_data_set_default_double(settings, "eyeblendpos", 50.0);
    obs_data_set_default_double(settings, "camerasmoothing", 0.0);
    obs_data_set_default_double(settings, "smoothingcrop", 8.0);
    obs_data_set_default_bool(settings, "mirrorquads", false);
    obs_data_set_default_bool(settings, "fillcanvas", true);
    obs_data_set_default_double(settings, "cropleft", 0.0);
    obs_data_set_default_double(settings, "cropright", 0.0);
    obs_data_set_default_double(settings, "croptop", 0.0);
    obs_data_set_default_double(settings, "cropbottom", 0.0);
}

static uint32_t win_openxr_mirror_lite_getwidth(void* data) {
    return static_cast<win_openxr_mirror_lite*>(data)->width;
}

static uint32_t win_openxr_mirror_lite_getheight(void* data) {
    return static_cast<win_openxr_mirror_lite*>(data)->height;
}

static void win_openxr_mirror_lite_show(void* data) {
    win_openxr_mirror_lite_init(data, true);
}

static void win_openxr_mirror_lite_hide(void* data) {
    win_openxr_mirror_lite_deinit(data);
}

static void* win_openxr_mirror_lite_create(obs_data_t* settings, obs_source_t* source) {
    auto* context = new (std::nothrow) win_openxr_mirror_lite{};
    if (!context)
        return nullptr;
    context->source = source;
    win_openxr_mirror_lite_update(context, settings);
    return context;
}

static void win_openxr_mirror_lite_destroy(void* data) {
    auto* context = static_cast<win_openxr_mirror_lite*>(data);
    win_openxr_mirror_lite_deinit(data);
    delete context;
}

static void win_openxr_mirror_lite_render(void* data, gs_effect_t* effect) {
    auto* context = static_cast<win_openxr_mirror_lite*>(data);

    if (context->initialized && context->surface &&
        (context->shared_handle != context->surface->sharedHandle[0] ||
         context->surface_generation != context->surface->surfaceGeneration.load(std::memory_order_acquire))) {
        info("mirror surface changed; reconnecting to generation %u",
             context->surface->surfaceGeneration.load(std::memory_order_relaxed));
        win_openxr_mirror_lite_deinit(data);
    }

    if (context->initialized && context->fill_canvas) {
        struct obs_video_info ovi = {};
        if (obs_get_video_info(&ovi) &&
            (ovi.base_width != context->canvas_width || ovi.base_height != context->canvas_height)) {
            info("recording canvas changed to %ux%u; recropping mirror", ovi.base_width, ovi.base_height);
            win_openxr_mirror_lite_deinit(data);
        }
    }

    if (context->active && !context->initialized) {
        win_openxr_mirror_lite_init(data);
    }

    if (!context->initialized || !context->texture || !context->active ||
        context->mirror_textures.size() != kMirrorTextureCount) {
        return;
    }

    D3D11_BOX box = {
        context->x,
        context->y,
        0,
        context->x + context->width,
        context->y + context->height,
        1,
    };

    const uint32_t latestFrame = context->surface ? context->surface->lastProcessedIndex.load() : 0;
    context->ctx11->CopySubresourceRegion(
        context->texCrop.Get(), 0, 0, 0, 0, context->mirror_textures[latestFrame % kMirrorTextureCount].Get(), 0, &box);
    context->ctx11->Flush();

    effect = obs_get_base_effect(OBS_EFFECT_OPAQUE);
    while (gs_effect_loop(effect, "Draw")) {
        obs_source_draw(context->texture, 0, 0, 0, 0, false);
    }
}

static void win_openxr_mirror_lite_tick(void* data, float seconds) {
    UNUSED_PARAMETER(seconds);
    auto* context = static_cast<win_openxr_mirror_lite*>(data);
    context->active = obs_source_active(context->source);

    if (context->surface)
        context->surface->frameNumber++;

    if (context->initialized && context->surface) {
        const ULONGLONG now = GetTickCount64();
        const std::uint32_t idx = context->surface->lastProcessedIndex.load();
        if (idx != context->last_index) {
            if (context->stall_warned)
                info("mirror frames resumed (frame %u)", idx);
            context->last_index = idx;
            context->last_index_tick = now;
            context->heartbeat_baseline = context->diag ? context->diag->layerHeartbeat.load() : 0;
            context->stall_warned = false;
        } else if (!context->stall_warned && now - context->last_index_tick > 10000) {
            context->stall_warned = true;
            warn("no new mirror frames for 10 s (frame stuck at %u)", idx);
        }
    }
}

static bool crop_preset_changed(obs_properties_t* props, obs_property_t* p, obs_data_t* s) {
    UNUSED_PARAMETER(props);
    UNUSED_PARAMETER(p);
    const int sel = static_cast<int>(obs_data_get_int(s, "croppreset")) - 1;
    if (sel < 0 || sel >= static_cast<int>(croppresets.size()))
        return false;
    const crop& c = croppresets[sel].crop;
    obs_data_set_double(s, "cropleft", std::clamp(c.left, 0.0, 100.0));
    obs_data_set_double(s, "cropright", std::clamp(c.right, 0.0, 100.0));
    obs_data_set_double(s, "croptop", std::clamp(c.top, 0.0, 100.0));
    obs_data_set_double(s, "cropbottom", std::clamp(c.bottom, 0.0, 100.0));
    return true;
}

static bool crop_preset_manual(obs_properties_t* props, obs_property_t* p, obs_data_t* s) {
    UNUSED_PARAMETER(props);
    UNUSED_PARAMETER(p);
    if (obs_data_get_int(s, "croppreset") != 0) {
        obs_data_set_int(s, "croppreset", 0);
        return true;
    }
    return false;
}

static bool button_reset_callback(obs_properties_t* props, obs_property_t* p, void* data) {
    UNUSED_PARAMETER(props);
    UNUSED_PARAMETER(p);
    auto* context = static_cast<win_openxr_mirror_lite*>(data);
    if (GetTickCount64() - context->lastCheckTick < 2000)
        return false;
    context->lastCheckTick = GetTickCount64();
    win_openxr_mirror_lite_deinit(data);
    return false;
}

static obs_properties_t* win_openxr_mirror_lite_properties(void* data) {
    UNUSED_PARAMETER(data);
    obs_properties_t* props = obs_properties_create();
    obs_property_t* p = nullptr;

    p = obs_properties_add_list(
        props, "captureeye", obs_module_text("EyeCapture"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(p, obs_module_text("EyeLeft"), 0);
    obs_property_list_add_int(p, obs_module_text("EyeRight"), 1);
    obs_property_list_add_int(p, obs_module_text("EyeBoth"), 2);

    obs_properties_add_float_slider(props, "eyeoverlap", obs_module_text("EyeOverlap"), 0.0, 100.0, 0.1);
    obs_properties_add_float_slider(props, "eyeblend", obs_module_text("EyeBlend"), 0.0, 100.0, 0.1);
    obs_properties_add_float_slider(props, "eyeblendpos", obs_module_text("EyeBlendPosition"), 0.0, 100.0, 0.1);

    obs_properties_add_float_slider(props, "camerasmoothing", obs_module_text("CameraSmoothing"), 0.0, 100.0, 1.0);
    obs_properties_add_float_slider(props, "smoothingcrop", obs_module_text("SmoothingCrop"), 0.0, 25.0, 0.5);

    obs_properties_add_bool(props, "mirrorquads", obs_module_text("MirrorQuadLayers"));
    obs_properties_add_bool(props, "fillcanvas", obs_module_text("FillCanvas"));

    p = obs_properties_add_list(
        props, "croppreset", obs_module_text("CropPreset"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(p, obs_module_text("CropPresetNone"), 0);
    int i = 1;
    for (const auto& c : croppresets) {
        obs_property_list_add_int(p, c.name, i++);
    }
    obs_property_set_modified_callback(p, crop_preset_changed);

    p = obs_properties_add_float_slider(props, "croptop", obs_module_text("CropTopPercentage"), 0.0, 100.0, 0.1);
    obs_property_set_modified_callback(p, crop_preset_manual);
    p = obs_properties_add_float_slider(props, "cropbottom", obs_module_text("CropBottomPercentage"), 0.0, 100.0, 0.1);
    obs_property_set_modified_callback(p, crop_preset_manual);
    p = obs_properties_add_float_slider(props, "cropleft", obs_module_text("CropLeftPercentage"), 0.0, 100.0, 0.1);
    obs_property_set_modified_callback(p, crop_preset_manual);
    p = obs_properties_add_float_slider(props, "cropright", obs_module_text("CropRightPercentage"), 0.0, 100.0, 0.1);
    obs_property_set_modified_callback(p, crop_preset_manual);

    obs_properties_add_button(props, "reinit", obs_module_text("ReinitializeSource"), button_reset_callback);
    return props;
}

static void load_presets(void) {
    croppresets.clear();
    char* presets_file = obs_module_file("win_openxr_mirror_lite-presets.ini");
    if (!presets_file)
        return;

    FILE* f = fopen(presets_file, "rb");
    if (f) {
        char line[512];
        while (fgets(line, sizeof(line), f)) {
            croppreset p{};
            if (sscanf(line, "%lf,%lf,%lf,%lf,%127[^\r\n]", &p.crop.top, &p.crop.bottom, &p.crop.left, &p.crop.right, p.name) == 5) {
                croppresets.push_back(p);
            }
        }
        fclose(f);
    }
    bfree(presets_file);
}

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("win_openxr_mirror_lite", "en-US")

bool obs_module_load(void) {
    blog(LOG_INFO, "plugin version %s (OpenXR-only)", kPluginVersion);

    obs_source_info info = {};
    info.id = "openxr_mirror_lite_capture";
    info.type = OBS_SOURCE_TYPE_INPUT;
    info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
    info.get_name = win_openxr_mirror_lite_get_name;
    info.create = win_openxr_mirror_lite_create;
    info.destroy = win_openxr_mirror_lite_destroy;
    info.update = win_openxr_mirror_lite_update;
    info.get_defaults = win_openxr_mirror_lite_defaults;
    info.show = win_openxr_mirror_lite_show;
    info.hide = win_openxr_mirror_lite_hide;
    info.get_width = win_openxr_mirror_lite_getwidth;
    info.get_height = win_openxr_mirror_lite_getheight;
    info.video_render = win_openxr_mirror_lite_render;
    info.video_tick = win_openxr_mirror_lite_tick;
    info.get_properties = win_openxr_mirror_lite_properties;
    obs_register_source(&info);
    load_presets();
    return true;
}

void obs_module_unload(void) {}
