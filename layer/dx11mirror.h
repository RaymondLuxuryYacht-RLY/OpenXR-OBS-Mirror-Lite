#pragma once

#include "pch.h"
#include "obs_mirror_ipc.h"
#include "dxgi_format_info.h"

namespace Mirror {

    using obs_mirror_ipc::DxgiFormatInfo;
    using obs_mirror_ipc::GetFormatInfo;

    class D3D11Mirror {
      public:
        explicit D3D11Mirror(IDXGIAdapter* adapter = nullptr);
        ~D3D11Mirror();

        D3D11Mirror(const D3D11Mirror&) = delete;
        D3D11Mirror& operator=(const D3D11Mirror&) = delete;

        bool initialized() const;

        void createSharedMirrorTexture(const XrSwapchain& swapchain, const ComPtr<ID3D11Texture2D>& tex);

        void createSharedMirrorTexture(const XrSwapchain& swapchain,
                                       const HANDLE& textureHandle,
                                       const HANDLE& fenceHandle);

        void removeSwapchain(const XrSwapchain swapchain);

        void notifyFenceValue(const XrSwapchain swapchain, const UINT64 value);

        bool enabled() const;

        void flush();

        void addSpace(const XrSpace space, const XrReferenceSpaceCreateInfo* createInfo);
        void removeSpace(const XrSpace space);
        void clearSpaces();
        const XrReferenceSpaceCreateInfo* getSpaceInfo(const XrSpace space) const;

        // Quad overlay blend: renders onto the existing projection compositor target
        // without rebuilding the mirror ring (fixes BGRA-over-RGBA black screen).
        void Blend(const XrCompositionLayerProjectionView* view,
                   const XrFovf& hmdFov,
                   const XrCompositionLayerQuad* quad,
                   const XrSpace space,
                   const XrTime displayTime);

        bool Blend(const XrCompositionLayerProjectionView* view,
                   const XrFovf& hmdFov,
                   const DXGI_FORMAT format,
                   const XrSpace space,
                   const XrTime displayTime);

        bool Blend(const XrCompositionLayerProjectionView* view1,
                   const XrFovf& hmdFov1,
                   const XrCompositionLayerProjectionView* view2,
                   const XrFovf& hmdFov2,
                   const DXGI_FORMAT format,
                   const XrSpace viewSpace,
                   const XrTime displayTime);

        bool copyPerspectiveTex(const XrRect2Di& imgRect,
                                const uint32_t arraySlice,
                                const DXGI_FORMAT format,
                                const XrSwapchain& swapchain);

        void copyToMirror();
        void checkOBSRunning();

        uint32_t getEyeIndex() const;
        bool mirrorQuadLayers() const;

        void setApplicationInfo(const char* applicationName);

      private:
        struct SourceData {
            ComPtr<ID3D11Texture2D> _texture = nullptr;
            ComPtr<ID3D11ShaderResourceView> _quadTextureView = nullptr;
            ComPtr<IDXGIKeyedMutex> _keyedMutex = nullptr;
            ComPtr<ID3D11Fence> _copyFence = nullptr;
            UINT64 _copyFenceValue = 0;
            bool _isArray = false;
        };

        struct UVRect {
            float startX;
            float endX;
            float startY;
            float endY;
        };

        bool createMirrorSurface();
        void publishLayerDiagnostics();
        void logConsumerDetails();
        void noteSourceAcquire(bool acquired);
        bool createSourceView(SourceData& srcData);

        bool smoothingActive() const;
        void computeSmoothedDelta(const XrTime displayTime, const XrPosef& pose, const XrFovf& fov);
        void drawSmoothedEye(const XrCompositionLayerProjectionView* view,
                             const XrFovf& hmdFov,
                             const SourceData& src,
                             const XrRect2Di& targetRect,
                             const bool seamBlend,
                             const float alphaOverride,
                             const XrTime displayTime);

        static XrFovf scaleFovTan(const XrFovf& fov, const float scale);

        void syncToSource(const SourceData& srcData);
        void checkCopyTex(const uint32_t width, const uint32_t height, const DXGI_FORMAT format);
        void checkFOVs(const XrFovf& hmdFov, const XrFovf& viewFov);

        UVRect writeQuadUVs(const XrRect2Di& imgRect, const D3D11_TEXTURE2D_DESC& srcDesc);
        void writeBlendConstants(float blendStartX, float blendEndX, float texIndex, float alphaOverride);
        void bindQuadPipeline(const SourceData& srcData);
        void setTargetRect(const XrRect2Di& rect);
        void drawOrthoQuad();

        ComPtr<ID3D11Device> _d3d11MirrorDevice = nullptr;
        ComPtr<ID3D11DeviceContext> _d3d11MirrorContext = nullptr;
        ComPtr<ID3D11DeviceContext4> _d3d11MirrorContext4 = nullptr;
        ComPtr<ID3D11Fence> _obsCopyFence = nullptr;

        std::map<XrSwapchain, SourceData> _sourceData;
        obs_mirror_ipc::MirrorSurfaceData* _pMirrorSurfaceData = nullptr;
        obs_mirror_ipc::MirrorDiagnostics* _diag = nullptr;
        HANDLE _mapFile = nullptr;
        LUID _adapterLuid{};

        std::map<XrSpace, XrReferenceSpaceCreateInfo> _spaceInfo;

        ComPtr<ID3D11RenderTargetView> _targetView = nullptr;

        ComPtr<ID3D11VertexShader> _quadVShader = nullptr;
        ComPtr<ID3D11PixelShader> _quadPShader = nullptr;
        ComPtr<ID3D11PixelShader> _quadArrayPShader = nullptr;
        ComPtr<ID3D11InputLayout> _quadShaderLayout = nullptr;
        ComPtr<ID3D11Buffer> _quadConstantBuffer = nullptr;
        ComPtr<ID3D11Buffer> _quadConstantBlendBuffer = nullptr;
        ComPtr<ID3D11Buffer> _quadVertexBuffer = nullptr;
        ComPtr<ID3D11Buffer> _quadIndexBuffer = nullptr;
        ComPtr<ID3D11SamplerState> _quadSampleState = nullptr;
        ComPtr<ID3D11BlendState> _quadBlendState = nullptr;

        ComPtr<ID3D11Texture2D> _compositorTexture = nullptr;
        D3D11_TEXTURE2D_DESC _comp_desc{};
        std::vector<ComPtr<ID3D11Texture2D>> _mirrorTextures;

        uint32_t _frameCounter = 0;
        uint32_t _obsFrameCounter = 10;
        uint32_t _lastOBSFrameNumber = 0;
        bool _obsRunning = false;
        bool _initialized = false;
        uint32_t _acquireTimeoutStreak = 0;
        bool _acquireTimeoutWarned = false;
        ULONGLONG _lastRingBuildFailTick = 0;

        float _fovVertRatio = 1.f;
        float _fovHorizRatio = 1.f;
        float _loggedVertRatio = 0.f;
        float _loggedHorizRatio = 0.f;
        XrFovf _hmdFov{0.0f, 0.0f, 0.0f, 0.0f};
        XrFovf _viewFov{0.0f, 0.0f, 0.0f, 0.0f};

        XrTime _smoothLastTime = 0;
        XrTime _smoothRelTime = 0;
        bool _smoothValid = false;
        DirectX::XMFLOAT4 _smoothQuat{0.0f, 0.0f, 0.0f, 1.0f};
        DirectX::XMFLOAT3 _smoothPos{0.0f, 0.0f, 0.0f};
        DirectX::XMFLOAT4 _smoothRelQuat{0.0f, 0.0f, 0.0f, 1.0f};
        DirectX::XMFLOAT3 _smoothRelPos{0.0f, 0.0f, 0.0f};
    };

} // namespace Mirror
