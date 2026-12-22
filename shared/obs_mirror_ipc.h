#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace obs_mirror_ipc {

    inline constexpr wchar_t kSharedMemoryName[] = L"OpenXRObsMirrorLiteSurface";

    inline constexpr std::uint32_t kMirrorTextureCount = 3;

    inline constexpr std::uint32_t kDiagnosticsMagic = 0x4C4D584F; // "OXML"
    inline constexpr std::uint32_t kDiagnosticsVersion = 1;

    struct MirrorDiagnostics {
        // ---- Written by the OpenXR layer (game process) ----
        std::uint32_t layerMagic{0};
        std::uint32_t layerDiagVersion{0};
        std::uint32_t layerPid{0};
        std::uint32_t layerAdapterLuidLow{0};
        std::int32_t layerAdapterLuidHigh{0};
        std::atomic<std::uint32_t> layerHeartbeat{0};
        std::uint32_t mirrorWidth{0};
        std::uint32_t mirrorHeight{0};
        std::uint32_t mirrorFormat{0};
        char layerVersionString[32]{};
        char applicationName[64]{};

        // ---- Written by the OBS plugin (magic cleared on teardown) ----
        std::uint32_t pluginMagic{0};
        std::uint32_t pluginDiagVersion{0};
        std::uint32_t pluginPid{0};
        std::uint32_t pluginAdapterLuidLow{0};
        std::int32_t pluginAdapterLuidHigh{0};
        char pluginVersionString[32]{};
    };

    // Lives in a named shared-memory section written concurrently by the OpenXR
    // layer (inside the VR app) and the OBS plugin.
    struct MirrorSurfaceData {
        // Written by the layer: index of the frame most recently copied into
        // sharedHandle[lastProcessedIndex % kMirrorTextureCount].
        std::atomic<std::uint32_t> lastProcessedIndex{0};
        // Written by the OBS plugin every tick as a heartbeat.
        std::atomic<std::uint32_t> frameNumber{0};
        // Written by the OBS plugin: left = 0, right = 1, both (stitched) = 2.
        std::atomic<std::uint32_t> eyeIndex{0};
        // Written by the OBS plugin: 0 = hide OpenXR quad overlays, 1 = show.
        std::atomic<std::uint32_t> mirrorQuadLayers{0};
        std::atomic<float> overlap{50.0f};
        std::atomic<float> blend{50.0f};
        std::atomic<float> blendPos{50.0f};
        // Camera smoothing (recording only): 0 = off, 100 = maximum smoothing.
        std::atomic<float> smoothing{0.0f};
        // Tan-space crop percentage the smoother may pan within (0-25).
        std::atomic<float> smoothCrop{8.0f};
        std::uint64_t sharedHandle[kMirrorTextureCount] = {};
        // Published last whenever the layer replaces the shared texture ring.
        std::atomic<std::uint32_t> surfaceGeneration{0};

        MirrorDiagnostics diagnostics;

        void reset() {
            for (auto& handle : sharedHandle)
                handle = 0;
            surfaceGeneration.fetch_add(1, std::memory_order_release);
        }
    };

    static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
                  "Cross-process signalling requires lock-free 32-bit atomics");
    static_assert(std::atomic<float>::is_always_lock_free,
                  "Cross-process settings require lock-free float atomics");
    static_assert(sizeof(MirrorSurfaceData) <= 4096,
                  "MirrorSurfaceData must fit inside a single memory page");

} // namespace obs_mirror_ipc
