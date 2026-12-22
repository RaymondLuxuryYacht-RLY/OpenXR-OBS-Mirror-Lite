#include "pch.h"
#include "dx11mirror.h"
#include "log.h"
#include "util.h"
#include "layer.h"
#include "obs_mirror_ipc.h"

#include <new>

namespace {

#define CHECK_DX(expression)                                                                                           \
    do {                                                                                                               \
        HRESULT res = (expression);                                                                                    \
        if (FAILED(res)) {                                                                                             \
            Log("DX Call failed with: 0x%08x\n", res);                                                                 \
            Log("CHECK_DX failed on: " #expression "\n");                                                              \
        }                                                                                                              \
    } while (0)

    constexpr DWORD kAcquireTimeoutMs = 8;
    constexpr float kSmoothingPlaneDistance = 2.0f;
    constexpr float kSmoothingMarginSafety = 0.85f;

    class ScopedKeyedMutex {
      public:
        explicit ScopedKeyedMutex(IDXGIKeyedMutex* mutex) : _mutex(mutex) {
            _acquired = !_mutex || _mutex->AcquireSync(0, kAcquireTimeoutMs) == S_OK;
        }
        ~ScopedKeyedMutex() {
            if (_mutex && _acquired)
                _mutex->ReleaseSync(0);
        }
        ScopedKeyedMutex(const ScopedKeyedMutex&) = delete;
        ScopedKeyedMutex& operator=(const ScopedKeyedMutex&) = delete;

        bool acquired() const {
            return _acquired;
        }

      private:
        IDXGIKeyedMutex* _mutex;
        bool _acquired;
    };

} // namespace

namespace Mirror {

    using namespace layer_OpenXRMirrorLite::log;
    using namespace DirectX;
    using obs_mirror_ipc::kMirrorTextureCount;
    using obs_mirror_ipc::MirrorSurfaceData;

    XMMATRIX d3dXrProjection(XrFovf fov, float clip_near, float clip_far) {
        const float left = clip_near * tanf(fov.angleLeft);
        const float right = clip_near * tanf(fov.angleRight);
        const float down = clip_near * tanf(fov.angleDown);
        const float up = clip_near * tanf(fov.angleUp);
        return XMMatrixPerspectiveOffCenterRH(left, right, down, up, clip_near, clip_far);
    }

    struct quad_transform_buffer_t {
        XMFLOAT4X4 world;
        XMFLOAT4X4 viewproj;
    };

    struct quad_blend_buffer_t {
        float blendStartX;
        float blendEndX;
        float texIndex;
        float alphaOverride;
    };

    constexpr char quad_vs_code[] = R"_(
cbuffer TransformBuffer : register(b0) {
    float4x4 world;
    float4x4 viewproj;
};

struct vsIn {
    float4 pos  : POSITION;
    float2 tex  : TEXCOORD0;
};

struct psIn {
    float4 pos : SV_POSITION;
    float2 tex : TEXCOORD0;
};

psIn vs_quad(vsIn input)
{
    psIn output;
    output.pos = mul(mul(input.pos, world), viewproj);
    output.tex = input.tex;
    return output;
}
)_";

    constexpr char quad_ps_code[] = R"_(
cbuffer PSConstants : register(b1)
{
    float blendStartX;
    float blendEndX;
    float texIndex;
    float alphaOverride;
};

Texture2D shaderTexture : register(t0);
SamplerState SampleType : register(s0);

struct psIn {
    float4 pos : SV_POSITION;
    float2 tex : TEXCOORD0;
};

float4 ps_quad(psIn inputPS) : SV_TARGET
{
    float4 textureColor = shaderTexture.Sample(SampleType, inputPS.tex);
    float horizontalBlend = smoothstep(blendStartX, blendEndX, inputPS.tex.x);
    textureColor.a = (1.0 - alphaOverride) * horizontalBlend * textureColor.a + alphaOverride * horizontalBlend;
    return textureColor;
}
)_";

    constexpr char quad_array_ps_code[] = R"_(
cbuffer PSConstants : register(b1)
{
    float blendStartX;
    float blendEndX;
    float texIndex;
    float alphaOverride;
};

Texture2DArray shaderTexture : register(t0);
SamplerState SampleType : register(s0);

struct psIn {
    float4 pos : SV_POSITION;
    float2 tex : TEXCOORD0;
};

float4 ps_quad(psIn inputPS) : SV_TARGET
{
    float3 sampleCoord = float3(inputPS.tex.x, inputPS.tex.y, texIndex);
    float4 textureColor = shaderTexture.Sample(SampleType, sampleCoord);
    float horizontalBlend = smoothstep(blendStartX, blendEndX, inputPS.tex.x);
    textureColor.a = (1.0 - alphaOverride) * horizontalBlend * textureColor.a + alphaOverride * horizontalBlend;
    return textureColor;
}
)_";

    float quad_verts[] = {
        -0.5f,  0.5f, 0.0f, 1.0f,  0.0f, 0.0f,
        -0.5f, -0.5f, 0.0f, 1.0f,  0.0f, 1.0f,
         0.5f,  0.5f, 0.0f, 1.0f,  1.0f, 0.0f,
         0.5f, -0.5f, 0.0f, 1.0f,  1.0f, 1.0f
    };

    uint16_t quad_inds[] = {2, 1, 0, 2, 3, 1};

    ComPtr<ID3DBlob> d3d_compile_shader(const char* hlsl, const char* entrypoint, const char* target) {
        DWORD flags =
            D3DCOMPILE_PACK_MATRIX_COLUMN_MAJOR | D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS;
#ifdef _DEBUG
        flags |= D3DCOMPILE_SKIP_OPTIMIZATION | D3DCOMPILE_DEBUG;
#else
        flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif

        ComPtr<ID3DBlob> compiled;
        ComPtr<ID3DBlob> errors;
        const HRESULT result = D3DCompile(hlsl,
                                          strlen(hlsl),
                                          nullptr,
                                          nullptr,
                                          nullptr,
                                          entrypoint,
                                          target,
                                          flags,
                                          0,
                                          compiled.GetAddressOf(),
                                          errors.GetAddressOf());
        if (FAILED(result)) {
            Log("Error: D3DCompile failed (0x%08x)%s%s\n",
                result,
                errors ? ": " : "",
                errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            return nullptr;
        }
        return compiled;
    }

    D3D11Mirror::D3D11Mirror(IDXGIAdapter* adapter) {
        UINT creationFlags =
#ifdef _DEBUG
            D3D11_CREATE_DEVICE_DEBUG |
#endif
            D3D11_CREATE_DEVICE_BGRA_SUPPORT;

        HRESULT hr = D3D11CreateDevice(adapter,
                                       adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                                       0,
                                       creationFlags,
                                       nullptr,
                                       0,
                                       D3D11_SDK_VERSION,
                                       _d3d11MirrorDevice.ReleaseAndGetAddressOf(),
                                       nullptr,
                                       _d3d11MirrorContext.ReleaseAndGetAddressOf());
        if (FAILED(hr) && adapter) {
            Log("init: D3D11CreateDevice on game adapter failed (0x%08x), falling back to default\n", hr);
            hr = D3D11CreateDevice(nullptr,
                                   D3D_DRIVER_TYPE_HARDWARE,
                                   0,
                                   creationFlags,
                                   nullptr,
                                   0,
                                   D3D11_SDK_VERSION,
                                   _d3d11MirrorDevice.ReleaseAndGetAddressOf(),
                                   nullptr,
                                   _d3d11MirrorContext.ReleaseAndGetAddressOf());
        }
        if (FAILED(hr)) {
            Log("init: D3D11CreateDevice failed (0x%08x)\n", hr);
            return;
        }

        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> deviceAdapter;
        DXGI_ADAPTER_DESC adapterDesc{};
        if (SUCCEEDED(_d3d11MirrorDevice.As(&dxgiDevice)) &&
            SUCCEEDED(dxgiDevice->GetAdapter(deviceAdapter.ReleaseAndGetAddressOf())) &&
            SUCCEEDED(deviceAdapter->GetDesc(&adapterDesc))) {
            _adapterLuid = adapterDesc.AdapterLuid;
            Log("init: mirror device created on adapter '%ls' (LUID %08x:%08x)\n",
                adapterDesc.Description,
                _adapterLuid.HighPart,
                _adapterLuid.LowPart);
        }

        ComPtr<ID3D11Device5> device5;
        if (SUCCEEDED(_d3d11MirrorDevice.As(&device5)) && SUCCEEDED(_d3d11MirrorContext.As(&_d3d11MirrorContext4))) {
            if (FAILED(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(_obsCopyFence.ReleaseAndGetAddressOf())))) {
                _obsCopyFence = nullptr;
            }
        }

        const auto vShaderBlob = d3d_compile_shader(quad_vs_code, "vs_quad", "vs_5_0");
        const auto pShaderBlob = d3d_compile_shader(quad_ps_code, "ps_quad", "ps_5_0");
        const auto psArrayBlob = d3d_compile_shader(quad_array_ps_code, "ps_quad", "ps_5_0");
        if (!vShaderBlob || !pShaderBlob || !psArrayBlob) {
            Log("init: shader compilation failed\n");
            return;
        }
        CHECK_DX(_d3d11MirrorDevice->CreateVertexShader(vShaderBlob->GetBufferPointer(),
                                                        vShaderBlob->GetBufferSize(),
                                                        nullptr,
                                                        _quadVShader.ReleaseAndGetAddressOf()));
        CHECK_DX(_d3d11MirrorDevice->CreatePixelShader(pShaderBlob->GetBufferPointer(),
                                                       pShaderBlob->GetBufferSize(),
                                                       nullptr,
                                                       _quadPShader.ReleaseAndGetAddressOf()));
        CHECK_DX(_d3d11MirrorDevice->CreatePixelShader(psArrayBlob->GetBufferPointer(),
                                                       psArrayBlob->GetBufferSize(),
                                                       nullptr,
                                                       _quadArrayPShader.ReleaseAndGetAddressOf()));

        D3D11_INPUT_ELEMENT_DESC q_vert_desc[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        CHECK_DX(_d3d11MirrorDevice->CreateInputLayout(q_vert_desc,
                                                       static_cast<UINT>(_countof(q_vert_desc)),
                                                       vShaderBlob->GetBufferPointer(),
                                                       vShaderBlob->GetBufferSize(),
                                                       _quadShaderLayout.ReleaseAndGetAddressOf()));

        D3D11_SUBRESOURCE_DATA qVertBufferData = {quad_verts, 0, 0};
        D3D11_SUBRESOURCE_DATA qIndBufferData = {quad_inds, 0, 0};
        CD3D11_BUFFER_DESC qVertBufferDesc(
            sizeof(quad_verts), D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);
        CD3D11_BUFFER_DESC qIndBufferDesc(sizeof(quad_inds), D3D11_BIND_INDEX_BUFFER);
        CD3D11_BUFFER_DESC qConstBufferDesc(sizeof(quad_transform_buffer_t), D3D11_BIND_CONSTANT_BUFFER);
        CHECK_DX(_d3d11MirrorDevice->CreateBuffer(
            &qVertBufferDesc, &qVertBufferData, _quadVertexBuffer.ReleaseAndGetAddressOf()));
        CHECK_DX(_d3d11MirrorDevice->CreateBuffer(
            &qIndBufferDesc, &qIndBufferData, _quadIndexBuffer.ReleaseAndGetAddressOf()));
        CHECK_DX(_d3d11MirrorDevice->CreateBuffer(
            &qConstBufferDesc, nullptr, _quadConstantBuffer.ReleaseAndGetAddressOf()));

        CD3D11_BUFFER_DESC qConstBlendBufferDesc(
            sizeof(quad_blend_buffer_t), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);
        CHECK_DX(_d3d11MirrorDevice->CreateBuffer(
            &qConstBlendBufferDesc, nullptr, _quadConstantBlendBuffer.ReleaseAndGetAddressOf()));

        D3D11_SAMPLER_DESC samplerDesc{};
        samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        samplerDesc.MaxAnisotropy = 1;
        samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        samplerDesc.MinLOD = -FLT_MAX;
        samplerDesc.MaxLOD = FLT_MAX;
        CHECK_DX(_d3d11MirrorDevice->CreateSamplerState(&samplerDesc, _quadSampleState.ReleaseAndGetAddressOf()));

        D3D11_BLEND_DESC blendDesc{};
        blendDesc.RenderTarget[0].BlendEnable = TRUE;
        blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        CHECK_DX(_d3d11MirrorDevice->CreateBlendState(&blendDesc, _quadBlendState.ReleaseAndGetAddressOf()));

        if (!_quadVShader || !_quadPShader || !_quadArrayPShader || !_quadShaderLayout || !_quadVertexBuffer ||
            !_quadIndexBuffer || !_quadConstantBuffer || !_quadConstantBlendBuffer || !_quadSampleState ||
            !_quadBlendState) {
            Log("init: D3D resource creation failed, mirror disabled\n");
            return;
        }

        _d3d11MirrorContext->VSSetConstantBuffers(0, 1, _quadConstantBuffer.GetAddressOf());
        _d3d11MirrorContext->VSSetShader(_quadVShader.Get(), nullptr, 0);

        UINT stride = sizeof(float) * 6;
        UINT offset = 0;
        _d3d11MirrorContext->IASetVertexBuffers(0, 1, _quadVertexBuffer.GetAddressOf(), &stride, &offset);
        _d3d11MirrorContext->IASetIndexBuffer(_quadIndexBuffer.Get(), DXGI_FORMAT_R16_UINT, 0);
        _d3d11MirrorContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        _d3d11MirrorContext->IASetInputLayout(_quadShaderLayout.Get());

        if (!createMirrorSurface())
            return;

        _initialized = true;
    }

    D3D11Mirror::~D3D11Mirror() {
        if (_pMirrorSurfaceData) {
            Log("Unmapping mirror IPC surface\n");
            if (_diag && _diag->layerPid == GetCurrentProcessId())
                _pMirrorSurfaceData->reset();
            UnmapViewOfFile(_pMirrorSurfaceData);
            _pMirrorSurfaceData = nullptr;
        }
        if (_mapFile) {
            CloseHandle(_mapFile);
            _mapFile = nullptr;
        }
    }

    bool D3D11Mirror::initialized() const {
        return _initialized;
    }

    bool D3D11Mirror::createSourceView(SourceData& srcData) {
        D3D11_TEXTURE2D_DESC srcDesc{};
        srcData._texture->GetDesc(&srcDesc);

        Log("Creating shared mirror texture: W: %u H: %u Array: %u Format: %d\n",
            srcDesc.Width,
            srcDesc.Height,
            srcDesc.ArraySize,
            srcDesc.Format);

        DXGI_FORMAT preferredFormat = srcDesc.Format;
        DxgiFormatInfo info{};
        if (GetFormatInfo(srcDesc.Format, info)) {
            preferredFormat = info.bpc > 8 ? info.linear : info.srgb;
        } else {
            Log("Unknown DXGI texture format %d\n", srcDesc.Format);
        }

        srcData._isArray = srcDesc.ArraySize > 1;

        D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
        viewDesc.Format = preferredFormat;
        if (!srcData._isArray) {
            viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            viewDesc.Texture2D.MipLevels = 1;
            viewDesc.Texture2D.MostDetailedMip = 0;
        } else {
            viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            viewDesc.Texture2DArray.ArraySize = srcDesc.ArraySize;
            viewDesc.Texture2DArray.FirstArraySlice = 0;
            viewDesc.Texture2DArray.MipLevels = 1;
            viewDesc.Texture2DArray.MostDetailedMip = 0;
        }

        HRESULT hr = _d3d11MirrorDevice->CreateShaderResourceView(
            srcData._texture.Get(), &viewDesc, srcData._quadTextureView.ReleaseAndGetAddressOf());
        if (FAILED(hr) && viewDesc.Format != srcDesc.Format) {
            viewDesc.Format = srcDesc.Format;
            hr = _d3d11MirrorDevice->CreateShaderResourceView(
                srcData._texture.Get(), &viewDesc, srcData._quadTextureView.ReleaseAndGetAddressOf());
        }
        if (FAILED(hr)) {
            Log("CreateShaderResourceView failed (0x%08x) for format %d\n", hr, srcDesc.Format);
            return false;
        }
        return true;
    }

    void D3D11Mirror::createSharedMirrorTexture(const XrSwapchain& swapchain, const ComPtr<ID3D11Texture2D>& tex) {
        if (!_initialized || !tex)
            return;

        SourceData srcData;
        ComPtr<IDXGIResource> pOtherResource;
        CHECK_DX(tex->QueryInterface(IID_PPV_ARGS(&pOtherResource)));
        if (!pOtherResource)
            return;

        HANDLE sharedHandle = nullptr;
        const HRESULT handleHr = pOtherResource->GetSharedHandle(&sharedHandle);
        if (FAILED(handleHr) || !sharedHandle) {
            Log("createSharedMirrorTexture: GetSharedHandle failed (0x%08x)\n", handleHr);
            return;
        }

        ComPtr<IDXGIResource> openedResource;
        const HRESULT openHr = _d3d11MirrorDevice->OpenSharedResource(sharedHandle, IID_PPV_ARGS(&openedResource));
        if (FAILED(openHr) || !openedResource) {
            Log("createSharedMirrorTexture: OpenSharedResource failed (0x%08x)\n", openHr);
            return;
        }

        CHECK_DX(openedResource->QueryInterface(IID_PPV_ARGS(&srcData._texture)));
        if (!srcData._texture)
            return;

        srcData._texture.As(&srcData._keyedMutex);
        if (!createSourceView(srcData))
            return;

        Log("Mirror source registered for swapchain %p (D3D11, keyed mutex: %s)\n",
            swapchain,
            srcData._keyedMutex ? "yes" : "no");
        _sourceData[swapchain] = std::move(srcData);
    }

    void D3D11Mirror::createSharedMirrorTexture(const XrSwapchain& swapchain,
                                                const HANDLE& textureHandle,
                                                const HANDLE& fenceHandle) {
        if (!_initialized || !textureHandle)
            return;

        SourceData srcData;
        ComPtr<ID3D11Device1> pDevice;
        CHECK_DX(_d3d11MirrorDevice->QueryInterface(IID_PPV_ARGS(&pDevice)));
        if (!pDevice)
            return;

        const HRESULT openHr = pDevice->OpenSharedResource1(textureHandle, IID_PPV_ARGS(&srcData._texture));
        if (FAILED(openHr) || !srcData._texture) {
            Log("createSharedMirrorTexture: OpenSharedResource1 failed (0x%08x) for D3D12 swapchain %p\n",
                openHr,
                swapchain);
            return;
        }

        if (fenceHandle) {
            ComPtr<ID3D11Device5> device5;
            if (SUCCEEDED(_d3d11MirrorDevice.As(&device5))) {
                if (FAILED(device5->OpenSharedFence(fenceHandle, IID_PPV_ARGS(&srcData._copyFence)))) {
                    Log("OpenSharedFence failed; mirroring without copy synchronization\n");
                    srcData._copyFence = nullptr;
                }
            }
        }

        if (!createSourceView(srcData))
            return;

        Log("Mirror source registered for swapchain %p (D3D12, copy fence: %s)\n",
            swapchain,
            srcData._copyFence ? "yes" : "no");
        _sourceData[swapchain] = std::move(srcData);
    }

    void D3D11Mirror::removeSwapchain(const XrSwapchain swapchain) {
        _sourceData.erase(swapchain);
    }

    void D3D11Mirror::notifyFenceValue(const XrSwapchain swapchain, const UINT64 value) {
        auto it = _sourceData.find(swapchain);
        if (it != _sourceData.end())
            it->second._copyFenceValue = value;
    }

    void D3D11Mirror::syncToSource(const SourceData& srcData) {
        if (srcData._copyFence && _d3d11MirrorContext4)
            _d3d11MirrorContext4->Wait(srcData._copyFence.Get(), srcData._copyFenceValue);
    }

    XrFovf D3D11Mirror::scaleFovTan(const XrFovf& fov, const float scale) {
        XrFovf out;
        out.angleLeft = atanf(tanf(fov.angleLeft) * scale);
        out.angleRight = atanf(tanf(fov.angleRight) * scale);
        out.angleUp = atanf(tanf(fov.angleUp) * scale);
        out.angleDown = atanf(tanf(fov.angleDown) * scale);
        return out;
    }

    bool D3D11Mirror::smoothingActive() const {
        return _initialized && _pMirrorSurfaceData->smoothing.load(std::memory_order_relaxed) > 0.5f &&
               _pMirrorSurfaceData->smoothCrop.load(std::memory_order_relaxed) > 0.5f;
    }

    void D3D11Mirror::computeSmoothedDelta(const XrTime displayTime, const XrPosef& pose, const XrFovf& fov) {
        if (_smoothRelTime == displayTime)
            return;
        _smoothRelTime = displayTime;

        XMVECTOR qA = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&pose.orientation));
        const XMVECTOR pA = XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(&pose.position));

        if (XMVectorGetX(XMVector4LengthSq(qA)) < 0.25f) {
            _smoothRelQuat = {0.0f, 0.0f, 0.0f, 1.0f};
            _smoothRelPos = {0.0f, 0.0f, 0.0f};
            _smoothValid = false;
            return;
        }
        qA = XMQuaternionNormalize(qA);

        const float strength =
            std::clamp(_pMirrorSurfaceData->smoothing.load(std::memory_order_relaxed), 0.0f, 100.0f) / 100.0f;
        const float tau = 0.04f + strength * strength * 0.76f;

        const float dt = _smoothValid
                             ? std::clamp(static_cast<float>(displayTime - _smoothLastTime) * 1e-9f, 0.0f, 0.1f)
                             : 0.0f;
        _smoothLastTime = displayTime;

        XMVECTOR qS = XMLoadFloat4(&_smoothQuat);
        XMVECTOR pS = XMLoadFloat3(&_smoothPos);

        bool snap = !_smoothValid;
        if (!snap) {
            const float dot = std::min(fabsf(XMVectorGetX(XMQuaternionDot(qS, qA))), 1.0f);
            const float angle = 2.0f * acosf(dot);
            const float dist = XMVectorGetX(XMVector3Length(XMVectorSubtract(pA, pS)));
            snap = angle > XMConvertToRadians(25.0f) || dist > 0.5f;
        }

        if (snap) {
            qS = qA;
            pS = pA;
            _smoothValid = true;
        } else {
            const float alpha = 1.0f - expf(-dt / tau);
            qS = XMQuaternionNormalize(XMQuaternionSlerp(qS, qA, alpha));
            pS = XMVectorLerp(pS, pA, alpha);
        }

        const XMVECTOR qAInv = XMQuaternionInverse(qA);
        XMVECTOR relQ = XMQuaternionMultiply(qS, qAInv);
        XMVECTOR relP = XMVector3Rotate(XMVectorSubtract(pS, pA), qAInv);

        const float cropScale =
            1.0f - std::clamp(_pMirrorSurfaceData->smoothCrop.load(std::memory_order_relaxed), 0.0f, 25.0f) / 100.0f;
        const XrFovf cropFov = scaleFovTan(fov, cropScale);
        const float marginL = cropFov.angleLeft - fov.angleLeft;
        const float marginR = fov.angleRight - cropFov.angleRight;
        const float marginU = fov.angleUp - cropFov.angleUp;
        const float marginD = cropFov.angleDown - fov.angleDown;
        const float marginH = std::max(std::min(marginL, marginR), 0.0f) * kSmoothingMarginSafety;
        const float marginV = std::max(std::min(marginU, marginD), 0.0f) * kSmoothingMarginSafety;
        const float marginRoll = std::min(marginH, marginV) * 0.5f;

        const XMVECTOR fwd = XMVector3Rotate(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), relQ);
        const XMVECTOR right = XMVector3Rotate(XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f), relQ);
        const float yaw = atan2f(-XMVectorGetX(fwd), -XMVectorGetZ(fwd));
        const float pitch = asinf(std::clamp(XMVectorGetY(fwd), -1.0f, 1.0f));
        const float roll = atan2f(XMVectorGetY(right), XMVectorGetX(right));

        const float clampedYaw = std::clamp(yaw, -marginH, marginH);
        const float clampedPitch = std::clamp(pitch, -marginV, marginV);
        const float clampedRoll = std::clamp(roll, -marginRoll, marginRoll);

        bool rewound = false;
        if (clampedYaw != yaw || clampedPitch != pitch || clampedRoll != roll) {
            relQ = XMQuaternionRotationRollPitchYaw(clampedPitch, clampedYaw, clampedRoll);
            rewound = true;
        }

        const float posLimitX = tanf(std::max(marginH - fabsf(clampedYaw), 0.0f)) * kSmoothingPlaneDistance;
        const float posLimitY = tanf(std::max(marginV - fabsf(clampedPitch), 0.0f)) * kSmoothingPlaneDistance;
        XMFLOAT3 relPf{};
        XMStoreFloat3(&relPf, relP);
        const XMFLOAT3 clampedP{std::clamp(relPf.x, -posLimitX, posLimitX),
                                std::clamp(relPf.y, -posLimitY, posLimitY),
                                std::clamp(relPf.z, -0.10f, 0.10f)};
        if (clampedP.x != relPf.x || clampedP.y != relPf.y || clampedP.z != relPf.z) {
            relP = XMLoadFloat3(&clampedP);
            rewound = true;
        }

        if (rewound) {
            qS = XMQuaternionNormalize(XMQuaternionMultiply(relQ, qA));
            pS = XMVectorAdd(pA, XMVector3Rotate(relP, qA));
        }

        XMStoreFloat4(&_smoothQuat, qS);
        XMStoreFloat3(&_smoothPos, pS);
        XMStoreFloat4(&_smoothRelQuat, relQ);
        XMStoreFloat3(&_smoothRelPos, relP);
    }

    void D3D11Mirror::drawSmoothedEye(const XrCompositionLayerProjectionView* view,
                                      const XrFovf& /*hmdFov*/,
                                      const SourceData& src,
                                      const XrRect2Di& targetRect,
                                      const bool seamBlend,
                                      const float alphaOverride,
                                      const XrTime displayTime) {
        D3D11_TEXTURE2D_DESC srcDesc{};
        src._texture->GetDesc(&srcDesc);

        syncToSource(src);
        ScopedKeyedMutex lock(src._keyedMutex.Get());
        noteSourceAcquire(lock.acquired());
        if (!lock.acquired())
            return;

        const UVRect uv = writeQuadUVs(view->subImage.imageRect, srcDesc);

        float blendStartX = 0.0f;
        float blendEndX = 0.0f;
        if (seamBlend) {
            const float blendOffset = _pMirrorSurfaceData->blend.load(std::memory_order_relaxed) / 2.0f;
            const float blendPos = _pMirrorSurfaceData->blendPos.load(std::memory_order_relaxed);
            const float blendWidth = (uv.endX - uv.startX) / 100.0f;
            blendStartX = std::max(uv.startX, uv.startX + ((blendPos - blendOffset) * blendWidth));
            blendEndX = std::min(uv.endX, uv.startX + ((blendPos + blendOffset) * blendWidth));
        }
        const float texIndex = srcDesc.ArraySize > 1 ? static_cast<float>(view->subImage.imageArrayIndex) : 0.0f;
        writeBlendConstants(blendStartX, blendEndX, texIndex, alphaOverride);
        bindQuadPipeline(src);
        setTargetRect(targetRect);

        computeSmoothedDelta(displayTime, view->pose, view->fov);

        const float tanL = tanf(view->fov.angleLeft);
        const float tanR = tanf(view->fov.angleRight);
        const float tanU = tanf(view->fov.angleUp);
        const float tanD = tanf(view->fov.angleDown);
        const float quadW = (tanR - tanL) * kSmoothingPlaneDistance;
        const float quadH = (tanU - tanD) * kSmoothingPlaneDistance;
        const float quadCX = (tanR + tanL) * 0.5f * kSmoothingPlaneDistance;
        const float quadCY = (tanU + tanD) * 0.5f * kSmoothingPlaneDistance;

        const XMVECTOR poseQ =
            XMQuaternionNormalize(XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&view->pose.orientation)));
        const XMMATRIX poseA = XMMatrixAffineTransformation(
            DirectX::g_XMOne,
            DirectX::g_XMZero,
            poseQ,
            XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(&view->pose.position)));

        const XMMATRIX world = XMMatrixScaling(quadW, quadH, 1.0f) *
                               XMMatrixTranslation(quadCX, quadCY, -kSmoothingPlaneDistance) * poseA;

        const XMMATRIX relM = XMMatrixAffineTransformation(
            DirectX::g_XMOne, DirectX::g_XMZero, XMLoadFloat4(&_smoothRelQuat), XMLoadFloat3(&_smoothRelPos));
        const XMMATRIX viewM = XMMatrixInverse(nullptr, relM * poseA);

        const float cropScale =
            1.0f - std::clamp(_pMirrorSurfaceData->smoothCrop.load(std::memory_order_relaxed), 0.0f, 25.0f) / 100.0f;
        const XMMATRIX projM = d3dXrProjection(scaleFovTan(view->fov, cropScale), 0.05f, 100.0f);

        quad_transform_buffer_t transform_buffer{};
        XMStoreFloat4x4(&transform_buffer.viewproj, XMMatrixTranspose(viewM * projM));
        XMStoreFloat4x4(&transform_buffer.world, XMMatrixTranspose(world));
        _d3d11MirrorContext->UpdateSubresource(_quadConstantBuffer.Get(), 0, nullptr, &transform_buffer, 0, 0);
        _d3d11MirrorContext->DrawIndexed(static_cast<UINT>(_countof(quad_inds)), 0, 0);
    }

    bool D3D11Mirror::enabled() const {
        return _initialized && _obsRunning;
    }

    void D3D11Mirror::flush() {
        if (!_initialized)
            return;

        if (!smoothingActive())
            _smoothValid = false;

        _d3d11MirrorContext->Flush();
        if (_targetView) {
            _d3d11MirrorContext->OMSetRenderTargets(1, _targetView.GetAddressOf(), nullptr);
            float clearRGBA[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            _d3d11MirrorContext->ClearRenderTargetView(_targetView.Get(), clearRGBA);
        }
    }

    void D3D11Mirror::addSpace(const XrSpace space, const XrReferenceSpaceCreateInfo* createInfo) {
        _spaceInfo[space] = *createInfo;
    }

    void D3D11Mirror::removeSpace(const XrSpace space) {
        _spaceInfo.erase(space);
    }

    void D3D11Mirror::clearSpaces() {
        _spaceInfo.clear();
    }

    const XrReferenceSpaceCreateInfo* D3D11Mirror::getSpaceInfo(const XrSpace space) const {
        auto it = _spaceInfo.find(space);
        return it != _spaceInfo.end() ? &it->second : nullptr;
    }

    D3D11Mirror::UVRect D3D11Mirror::writeQuadUVs(const XrRect2Di& imgRect, const D3D11_TEXTURE2D_DESC& srcDesc) {
        UVRect uv{};
        uv.startX = static_cast<float>(imgRect.offset.x) / static_cast<float>(srcDesc.Width);
        uv.endX = static_cast<float>(imgRect.offset.x + imgRect.extent.width) / static_cast<float>(srcDesc.Width);
        uv.startY = static_cast<float>(imgRect.offset.y) / static_cast<float>(srcDesc.Height);
        uv.endY = static_cast<float>(imgRect.offset.y + imgRect.extent.height) / static_cast<float>(srcDesc.Height);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        CHECK_DX(_d3d11MirrorContext->Map(_quadVertexBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
        if (!mapped.pData)
            return uv;

        float* pBuffer = static_cast<float*>(mapped.pData);
        memcpy(pBuffer, quad_verts, sizeof(quad_verts));

        const uint32_t row = 6;
        pBuffer[0 * row + 4] = uv.startX;
        pBuffer[0 * row + 5] = uv.startY;
        pBuffer[1 * row + 4] = uv.startX;
        pBuffer[1 * row + 5] = uv.endY;
        pBuffer[2 * row + 4] = uv.endX;
        pBuffer[2 * row + 5] = uv.startY;
        pBuffer[3 * row + 4] = uv.endX;
        pBuffer[3 * row + 5] = uv.endY;

        _d3d11MirrorContext->Unmap(_quadVertexBuffer.Get(), 0);
        return uv;
    }

    void D3D11Mirror::writeBlendConstants(float blendStartX,
                                          float blendEndX,
                                          float texIndex,
                                          float alphaOverride) {
        quad_blend_buffer_t psCB1{blendStartX, blendEndX, texIndex, alphaOverride};
        D3D11_MAPPED_SUBRESOURCE mapped{};
        CHECK_DX(_d3d11MirrorContext->Map(_quadConstantBlendBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
        if (!mapped.pData)
            return;
        memcpy(mapped.pData, &psCB1, sizeof(psCB1));
        _d3d11MirrorContext->Unmap(_quadConstantBlendBuffer.Get(), 0);
    }

    void D3D11Mirror::bindQuadPipeline(const SourceData& srcData) {
        _d3d11MirrorContext->PSSetConstantBuffers(1, 1, _quadConstantBlendBuffer.GetAddressOf());
        _d3d11MirrorContext->PSSetShader(srcData._isArray ? _quadArrayPShader.Get() : _quadPShader.Get(), nullptr, 0);
        _d3d11MirrorContext->PSSetSamplers(0, 1, _quadSampleState.GetAddressOf());

        ID3D11ShaderResourceView* views[] = {srcData._quadTextureView.Get()};
        _d3d11MirrorContext->PSSetShaderResources(0, 1, views);

        float blend_factor[4] = {1.f, 1.f, 1.f, 1.f};
        _d3d11MirrorContext->OMSetBlendState(_quadBlendState.Get(), blend_factor, 0xffffffff);
    }

    void D3D11Mirror::setTargetRect(const XrRect2Di& rect) {
        D3D11_VIEWPORT viewport = CD3D11_VIEWPORT(static_cast<float>(rect.offset.x),
                                                  static_cast<float>(rect.offset.y),
                                                  static_cast<float>(rect.extent.width),
                                                  static_cast<float>(rect.extent.height));
        _d3d11MirrorContext->RSSetViewports(1, &viewport);
        D3D11_RECT rects[1];
        rects[0].top = rect.offset.y;
        rects[0].left = rect.offset.x;
        rects[0].bottom = rect.offset.y + rect.extent.height;
        rects[0].right = rect.offset.x + rect.extent.width;
        _d3d11MirrorContext->RSSetScissorRects(1, rects);

        _d3d11MirrorContext->OMSetRenderTargets(1, _targetView.GetAddressOf(), nullptr);
    }

    void D3D11Mirror::drawOrthoQuad() {
        XMMATRIX mat_projection = XMMatrixOrthographicLH(_fovHorizRatio, _fovVertRatio, 0.01f, 100.0f);

        quad_transform_buffer_t transform_buffer{};
        XMStoreFloat4x4(&transform_buffer.viewproj, XMMatrixTranspose(mat_projection));
        XMStoreFloat4x4(&transform_buffer.world, XMMatrixTranspose(XMMatrixTranslation(0.0f, 0.0f, 0.5f)));

        _d3d11MirrorContext->UpdateSubresource(_quadConstantBuffer.Get(), 0, nullptr, &transform_buffer, 0, 0);
        _d3d11MirrorContext->DrawIndexed(static_cast<UINT>(_countof(quad_inds)), 0, 0);
    }

    void D3D11Mirror::Blend(const XrCompositionLayerProjectionView* view,
                            const XrFovf& hmdFov,
                            const XrCompositionLayerQuad* quad,
                            const XrSpace viewSpace,
                            const XrTime displayTime) {
        if (!_initialized || !quad || !view)
            return;

        // Honor quad eyeVisibility for VDXR single-eye capture.
        const uint32_t eyeMode = getEyeIndex();
        if (eyeMode == 0 && quad->eyeVisibility == XR_EYE_VISIBILITY_RIGHT)
            return;
        if (eyeMode == 1 && quad->eyeVisibility == XR_EYE_VISIBILITY_LEFT)
            return;

        // Never rebuild the mirror ring for a quad layer's format (BGRA overlays
        // over RGBA games would otherwise flip the ring twice per frame).
        if (!_compositorTexture || _mirrorTextures.empty())
            return;

        auto it = _sourceData.find(quad->subImage.swapchain);
        if (it == _sourceData.end() || !it->second._texture)
            return;

        D3D11_TEXTURE2D_DESC srcDesc{};
        it->second._texture->GetDesc(&srcDesc);

        syncToSource(it->second);
        ScopedKeyedMutex lock(it->second._keyedMutex.Get());
        noteSourceAcquire(lock.acquired());
        if (!lock.acquired())
            return;

        writeQuadUVs(quad->subImage.imageRect, srcDesc);
        writeBlendConstants(0.0f, 0.0f, static_cast<float>(quad->subImage.imageArrayIndex), 0.0f);
        bindQuadPipeline(it->second);

        XrRect2Di rect = {{0, 0}, {static_cast<int32_t>(_comp_desc.Width), static_cast<int32_t>(_comp_desc.Height)}};
        setTargetRect(rect);

        XrFovf projectionFov = hmdFov;
        XMMATRIX cameraPose = XMMatrixAffineTransformation(
            DirectX::g_XMOne,
            DirectX::g_XMZero,
            XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&view->pose.orientation)),
            XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(&view->pose.position)));
        if (smoothingActive()) {
            computeSmoothedDelta(displayTime, view->pose, hmdFov);
            const XMMATRIX relM = XMMatrixAffineTransformation(
                DirectX::g_XMOne, DirectX::g_XMZero, XMLoadFloat4(&_smoothRelQuat), XMLoadFloat3(&_smoothRelPos));
            cameraPose = relM * cameraPose;
            const float cropScale =
            1.0f - std::clamp(_pMirrorSurfaceData->smoothCrop.load(std::memory_order_relaxed), 0.0f, 25.0f) / 100.0f;
            projectionFov = scaleFovTan(hmdFov, cropScale);
        }
        XMMATRIX mat_projection = d3dXrProjection(projectionFov, 0.05f, 100.0f);
        XMMATRIX mat_view = XMMatrixInverse(nullptr, cameraPose);

        quad_transform_buffer_t transform_buffer{};
        XMStoreFloat4x4(&transform_buffer.viewproj, XMMatrixTranspose(mat_view * mat_projection));

        XMFLOAT4 scalingVector = {
            quad->size.width * (static_cast<float>(view->subImage.imageRect.extent.width) /
                                static_cast<float>(_comp_desc.Width)),
            quad->size.height,
            1.f,
            1.f};
        XMMATRIX mat_model = XMMatrixAffineTransformation(
            XMLoadFloat4(&scalingVector),
            DirectX::g_XMZero,
            XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&quad->pose.orientation)),
            XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(&quad->pose.position)));

        XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY};
        XrSpaceLocation location{XR_TYPE_SPACE_LOCATION, &velocity};
        constexpr XrSpaceLocationFlags requiredFlags =
            XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
        if (viewSpace != XR_NULL_HANDLE &&
            XR_SUCCEEDED(
                layer_OpenXRMirrorLite::GetInstance()->xrLocateSpace(quad->space, viewSpace, displayTime, &location)) &&
            (location.locationFlags & requiredFlags) == requiredFlags) {
            XMMATRIX mat_space = XMMatrixAffineTransformation(
                DirectX::g_XMOne,
                DirectX::g_XMZero,
                XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&location.pose.orientation)),
                XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(&location.pose.position)));
            mat_model = XMMatrixMultiply(mat_model, mat_space);
        }

        XMStoreFloat4x4(&transform_buffer.world, XMMatrixTranspose(mat_model));
        _d3d11MirrorContext->UpdateSubresource(_quadConstantBuffer.Get(), 0, nullptr, &transform_buffer, 0, 0);
        _d3d11MirrorContext->DrawIndexed(static_cast<UINT>(_countof(quad_inds)), 0, 0);
    }

    bool D3D11Mirror::Blend(const XrCompositionLayerProjectionView* view,
                            const XrFovf& hmdFov,
                            const DXGI_FORMAT format,
                            const XrSpace /*viewSpace*/,
                            const XrTime displayTime) {
        if (!_initialized)
            return false;

        const bool smoothing = smoothingActive();
        if (!smoothing && XMScalarNearEqual(hmdFov.angleDown, view->fov.angleDown, 0.001f) &&
            XMScalarNearEqual(hmdFov.angleUp, view->fov.angleUp, 0.001f) &&
            XMScalarNearEqual(hmdFov.angleLeft, view->fov.angleLeft, 0.001f) &&
            XMScalarNearEqual(hmdFov.angleRight, view->fov.angleRight, 0.001f)) {
            return copyPerspectiveTex(
                view->subImage.imageRect, view->subImage.imageArrayIndex, format, view->subImage.swapchain);
        }

        auto it = _sourceData.find(view->subImage.swapchain);
        if (it == _sourceData.end() || !it->second._texture)
            return false;

        checkCopyTex(view->subImage.imageRect.extent.width, view->subImage.imageRect.extent.height, format);
        if (!_compositorTexture || _mirrorTextures.empty())
            return false;

        if (smoothing) {
            const XrRect2Di rect = {{0, 0}, view->subImage.imageRect.extent};
            drawSmoothedEye(view, hmdFov, it->second, rect, false, 1.0f, displayTime);
            return true;
        }

        D3D11_TEXTURE2D_DESC srcDesc{};
        it->second._texture->GetDesc(&srcDesc);

        syncToSource(it->second);
        ScopedKeyedMutex lock(it->second._keyedMutex.Get());
        noteSourceAcquire(lock.acquired());
        if (!lock.acquired())
            return true;

        writeQuadUVs(view->subImage.imageRect, srcDesc);
        const float texIndex = srcDesc.ArraySize > 1 ? static_cast<float>(view->subImage.imageArrayIndex) : 0.0f;
        writeBlendConstants(0.0f, 0.0f, texIndex, 1.0f);
        bindQuadPipeline(it->second);

        XrRect2Di rect = {{0, 0}, view->subImage.imageRect.extent};
        setTargetRect(rect);

        checkFOVs(hmdFov, view->fov);
        drawOrthoQuad();
        return true;
    }

    bool D3D11Mirror::Blend(const XrCompositionLayerProjectionView* view1,
                            const XrFovf& hmdFov1,
                            const XrCompositionLayerProjectionView* view2,
                            const XrFovf& hmdFov2,
                            const DXGI_FORMAT format,
                            const XrSpace /*viewSpace*/,
                            const XrTime displayTime) {
        if (!_initialized)
            return false;

        auto it1 = _sourceData.find(view1->subImage.swapchain);
        if (it1 == _sourceData.end() || !it1->second._texture)
            return false;

        auto it2 = _sourceData.find(view2->subImage.swapchain);
        if (it2 == _sourceData.end() || !it2->second._texture)
            return false;

        checkCopyTex(view1->subImage.imageRect.extent.width, view1->subImage.imageRect.extent.height, format);
        if (!_compositorTexture || _mirrorTextures.empty())
            return false;

        const bool smoothing = smoothingActive();
        if (smoothing) {
            const XrRect2Di rect = {{0, 0}, view1->subImage.imageRect.extent};
            drawSmoothedEye(view1, hmdFov1, it1->second, rect, false, 0.0f, displayTime);
        } else if (XMScalarNearEqual(hmdFov1.angleDown, view1->fov.angleDown, 0.001f) &&
                   XMScalarNearEqual(hmdFov1.angleUp, view1->fov.angleUp, 0.001f) &&
                   XMScalarNearEqual(hmdFov1.angleLeft, view1->fov.angleLeft, 0.001f) &&
                   XMScalarNearEqual(hmdFov1.angleRight, view1->fov.angleRight, 0.001f)) {
            copyPerspectiveTex(
                view1->subImage.imageRect, view1->subImage.imageArrayIndex, format, view1->subImage.swapchain);
        } else {
            D3D11_TEXTURE2D_DESC srcDesc{};
            it1->second._texture->GetDesc(&srcDesc);

            syncToSource(it1->second);
            ScopedKeyedMutex lock(it1->second._keyedMutex.Get());
            noteSourceAcquire(lock.acquired());
            if (lock.acquired()) {
                writeQuadUVs(view1->subImage.imageRect, srcDesc);
                const float texIndex =
                    srcDesc.ArraySize > 1 ? static_cast<float>(view1->subImage.imageArrayIndex) : 0.0f;
                writeBlendConstants(0.0f, 0.0f, texIndex, 0.0f);
                bindQuadPipeline(it1->second);

                XrRect2Di rect = {{0, 0}, view1->subImage.imageRect.extent};
                setTargetRect(rect);

                checkFOVs(hmdFov1, view1->fov);
                drawOrthoQuad();
            }
        }

        if (smoothing) {
            XrRect2Di rect = {{0, 0}, view2->subImage.imageRect.extent};
            rect.offset.x += static_cast<int32_t>(
                (rect.extent.width * _pMirrorSurfaceData->overlap.load(std::memory_order_relaxed)) / 100.0f);
            drawSmoothedEye(view2, hmdFov2, it2->second, rect, true, 1.0f, displayTime);
        } else {
            D3D11_TEXTURE2D_DESC srcDesc{};
            it2->second._texture->GetDesc(&srcDesc);

            syncToSource(it2->second);
            ScopedKeyedMutex lock(it2->second._keyedMutex.Get());
            noteSourceAcquire(lock.acquired());
            if (!lock.acquired())
                return true;

            const UVRect uv = writeQuadUVs(view2->subImage.imageRect, srcDesc);
            const float blendOffset = _pMirrorSurfaceData->blend.load(std::memory_order_relaxed) / 2.0f;
            const float blendPos = _pMirrorSurfaceData->blendPos.load(std::memory_order_relaxed);
            const float blendWidth = (uv.endX - uv.startX) / 100.0f;
            const float blendStartX = std::max(uv.startX, uv.startX + ((blendPos - blendOffset) * blendWidth));
            const float blendEndX = std::min(uv.endX, uv.startX + ((blendPos + blendOffset) * blendWidth));
            const float texIndex = srcDesc.ArraySize > 1 ? static_cast<float>(view2->subImage.imageArrayIndex) : 0.0f;
            writeBlendConstants(blendStartX, blendEndX, texIndex, 1.0f);
            bindQuadPipeline(it2->second);

            XrRect2Di rect = {{0, 0}, view2->subImage.imageRect.extent};
            rect.offset.x += static_cast<int32_t>(
                (rect.extent.width * _pMirrorSurfaceData->overlap.load(std::memory_order_relaxed)) / 100.0f);
            setTargetRect(rect);

            checkFOVs(hmdFov2, view2->fov);
            drawOrthoQuad();
        }
        return true;
    }

    void D3D11Mirror::checkFOVs(const XrFovf& hmdFov, const XrFovf& viewFov) {
        if (hmdFov.angleDown != _hmdFov.angleDown || hmdFov.angleUp != _hmdFov.angleUp ||
            hmdFov.angleLeft != _hmdFov.angleLeft || hmdFov.angleRight != _hmdFov.angleRight ||
            viewFov.angleDown != _viewFov.angleDown || viewFov.angleUp != _viewFov.angleUp ||
            viewFov.angleLeft != _viewFov.angleLeft || viewFov.angleRight != _viewFov.angleRight) {
            _hmdFov = hmdFov;
            _viewFov = viewFov;

            const float hmdleft = tanf(hmdFov.angleLeft);
            const float hmdright = tanf(hmdFov.angleRight);
            const float hmddown = tanf(hmdFov.angleDown);
            const float hmdup = tanf(hmdFov.angleUp);

            const float viewleft = tanf(viewFov.angleLeft);
            const float viewright = tanf(viewFov.angleRight);
            const float viewdown = tanf(viewFov.angleDown);
            const float viewup = tanf(viewFov.angleUp);

            const auto axisRatio = [](float hmdA, float viewA, float hmdB, float viewB) {
                if (fabsf(viewA) < 1e-6f || fabsf(viewB) < 1e-6f)
                    return 1.f;
                const float ratio = ((hmdA / viewA) + (hmdB / viewB)) / 2.f;
                return ratio > 0.f ? ratio : 1.f;
            };

            const float vertRatio = axisRatio(hmddown, viewdown, hmdup, viewup);
            const float horizRatio = axisRatio(hmdleft, viewleft, hmdright, viewright);
            _fovVertRatio = std::min(vertRatio, 1.f);
            _fovHorizRatio = std::min(horizRatio, 1.f);

            if (fabsf(_fovHorizRatio - _loggedHorizRatio) > 0.002f ||
                fabsf(_fovVertRatio - _loggedVertRatio) > 0.002f) {
                _loggedHorizRatio = _fovHorizRatio;
                _loggedVertRatio = _fovVertRatio;
                Log("Mirror FOV rescale: %.3f x %.3f of rendered image\n", _fovHorizRatio, _fovVertRatio);
            }
        }
    }

    bool D3D11Mirror::copyPerspectiveTex(const XrRect2Di& imgRect,
                                         const uint32_t arraySlice,
                                         const DXGI_FORMAT format,
                                         const XrSwapchain& swapchain) {
        if (!_initialized)
            return false;

        auto it = _sourceData.find(swapchain);
        if (it == _sourceData.end() || !it->second._texture)
            return false;

        checkCopyTex(imgRect.extent.width, imgRect.extent.height, format);
        if (!_compositorTexture)
            return false;

        D3D11_TEXTURE2D_DESC srcDesc{};
        it->second._texture->GetDesc(&srcDesc);
        const UINT slice = arraySlice < srcDesc.ArraySize ? arraySlice : 0;
        const UINT subresource = D3D11CalcSubresource(0, slice, srcDesc.MipLevels);

        syncToSource(it->second);
        ScopedKeyedMutex lock(it->second._keyedMutex.Get());
        noteSourceAcquire(lock.acquired());
        if (!lock.acquired())
            return true;

        D3D11_BOX sourceRegion{};
        sourceRegion.left = imgRect.offset.x;
        sourceRegion.right = imgRect.offset.x + imgRect.extent.width;
        sourceRegion.top = imgRect.offset.y;
        sourceRegion.bottom = imgRect.offset.y + imgRect.extent.height;
        sourceRegion.front = 0;
        sourceRegion.back = 1;
        _d3d11MirrorContext->CopySubresourceRegion(
            _compositorTexture.Get(), 0, 0, 0, 0, it->second._texture.Get(), subresource, &sourceRegion);
        return true;
    }

    void D3D11Mirror::checkCopyTex(const uint32_t srcWidth, const uint32_t height, const DXGI_FORMAT format) {
        if (!_initialized || srcWidth == 0 || height == 0)
            return;

        DxgiFormatInfo info{};
        if (!GetFormatInfo(format, info)) {
            Log("Unknown DXGI texture format %d\n", format);
            return;
        }

        const bool linear = info.bpc > 8;
        const DXGI_FORMAT renderFormat = linear ? info.linear : info.srgb;
        const float separation =
            _pMirrorSurfaceData->eyeIndex == 2
                ? std::clamp(_pMirrorSurfaceData->overlap.load(std::memory_order_relaxed), 0.0f, 100.0f) / 100.0f
                : 0.0f;
        uint32_t targetWidth = static_cast<uint32_t>(srcWidth * (1.0f + separation));
        targetWidth += targetWidth % 2;

        bool needsRebuild = !_compositorTexture || !_targetView || _mirrorTextures.size() != kMirrorTextureCount;
        if (_compositorTexture) {
            D3D11_TEXTURE2D_DESC currentDesc{};
            _compositorTexture->GetDesc(&currentDesc);
            needsRebuild = needsRebuild || currentDesc.Width != targetWidth || currentDesc.Height != height ||
                           currentDesc.Format != renderFormat;
        }
        if (!needsRebuild)
            return;

        if (_lastRingBuildFailTick != 0 && GetTickCount64() - _lastRingBuildFailTick < 1000)
            return;

        uint32_t nextGeneration = _pMirrorSurfaceData->surfaceGeneration.load(std::memory_order_relaxed) + 1;
        if (nextGeneration == 0)
            nextGeneration = 1;

        _pMirrorSurfaceData->sharedHandle[0] = 0;
        MemoryBarrier();
        for (uint32_t i = 1; i < kMirrorTextureCount; ++i)
            _pMirrorSurfaceData->sharedHandle[i] = 0;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = targetWidth;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = renderFormat;
        desc.SampleDesc.Count = 1;
        desc.SampleDesc.Quality = 0;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.CPUAccessFlags = 0;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

        Log("Creating mirror textures w %u h %u format %d\n", desc.Width, desc.Height, format);
        const auto failRingBuild = [this]() { _lastRingBuildFailTick = GetTickCount64(); };

        ComPtr<ID3D11Texture2D> newCompositorTexture;
        CHECK_DX(_d3d11MirrorDevice->CreateTexture2D(&desc, nullptr, newCompositorTexture.GetAddressOf()));
        if (!newCompositorTexture) {
            failRingBuild();
            return;
        }

        desc.Format = info.linear;
        std::vector<ComPtr<ID3D11Texture2D>> newMirrorTextures(kMirrorTextureCount);
        uint64_t newSharedHandles[kMirrorTextureCount] = {};
        for (size_t i = 0; i < newMirrorTextures.size(); ++i) {
            auto& texture = newMirrorTextures[i];
            CHECK_DX(_d3d11MirrorDevice->CreateTexture2D(&desc, nullptr, texture.GetAddressOf()));
            if (!texture) {
                failRingBuild();
                return;
            }

            ComPtr<IDXGIResource> resource;
            CHECK_DX(texture->QueryInterface(IID_PPV_ARGS(&resource)));
            if (!resource) {
                failRingBuild();
                return;
            }

            HANDLE sharedHandle = nullptr;
            if (FAILED(resource->GetSharedHandle(&sharedHandle)) || !sharedHandle) {
                failRingBuild();
                return;
            }

            newSharedHandles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(sharedHandle));
        }

        D3D11_RENDER_TARGET_VIEW_DESC targetDesc{};
        targetDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        targetDesc.Format = renderFormat;
        targetDesc.Texture2D.MipSlice = 0;
        ComPtr<ID3D11RenderTargetView> newTargetView;
        CHECK_DX(_d3d11MirrorDevice->CreateRenderTargetView(
            newCompositorTexture.Get(), &targetDesc, newTargetView.GetAddressOf()));
        if (!newTargetView) {
            failRingBuild();
            return;
        }

        _lastRingBuildFailTick = 0;
        _compositorTexture = std::move(newCompositorTexture);
        _mirrorTextures = std::move(newMirrorTextures);
        _targetView = std::move(newTargetView);
        _compositorTexture->GetDesc(&_comp_desc);

        for (uint32_t i = 1; i < kMirrorTextureCount; ++i)
            _pMirrorSurfaceData->sharedHandle[i] = newSharedHandles[i];
        MemoryBarrier();
        _pMirrorSurfaceData->sharedHandle[0] = newSharedHandles[0];
        _pMirrorSurfaceData->surfaceGeneration.store(nextGeneration, std::memory_order_release);
        if (_diag) {
            _diag->mirrorWidth = _comp_desc.Width;
            _diag->mirrorHeight = _comp_desc.Height;
            _diag->mirrorFormat = static_cast<uint32_t>(info.linear);
        }

        Log("Compositor texture generation %u: %u x %u format %d\n",
            nextGeneration,
            _comp_desc.Width,
            _comp_desc.Height,
            _comp_desc.Format);
    }

    void D3D11Mirror::copyToMirror() {
        if (!_initialized || !_compositorTexture || _mirrorTextures.size() != kMirrorTextureCount)
            return;

        ++_frameCounter;
        auto& tex = _mirrorTextures[_frameCounter % kMirrorTextureCount];
        if (!tex)
            return;

        _d3d11MirrorContext->CopyResource(tex.Get(), _compositorTexture.Get());

        if (_obsCopyFence && _d3d11MirrorContext4) {
            _d3d11MirrorContext4->Signal(_obsCopyFence.Get(), _frameCounter);
            _pMirrorSurfaceData->lastProcessedIndex = static_cast<uint32_t>(_obsCopyFence->GetCompletedValue());
        } else {
            _pMirrorSurfaceData->lastProcessedIndex = _frameCounter > 0 ? _frameCounter - 1 : 0;
        }
    }

    void D3D11Mirror::checkOBSRunning() {
        if (!_initialized) {
            _obsRunning = false;
            return;
        }

        if (_diag)
            _diag->layerHeartbeat.fetch_add(1, std::memory_order_relaxed);

        const uint32_t frameNumber = _pMirrorSurfaceData->frameNumber;
        if (_lastOBSFrameNumber == frameNumber) {
            if (_obsFrameCounter <= 10)
                _obsFrameCounter++;
        } else {
            _obsFrameCounter = 0;
        }

        const bool wasRunning = _obsRunning;
        _obsRunning = _obsFrameCounter <= 10;
        _lastOBSFrameNumber = frameNumber;

        if (_obsRunning != wasRunning) {
            if (_obsRunning) {
                Log("OBS plugin heartbeat detected (frame %u): mirroring enabled\n", frameNumber);
                logConsumerDetails();
            } else {
                Log("OBS plugin heartbeat lost (last frame %u): mirroring paused\n", frameNumber);
            }
        }
    }

    void D3D11Mirror::logConsumerDetails() {
        if (!_diag)
            return;

        if (_diag->pluginMagic == obs_mirror_ipc::kDiagnosticsMagic) {
            Log("OBS plugin: pid %u, version %s, adapter LUID %08x:%08x\n",
                _diag->pluginPid,
                _diag->pluginVersionString[0] ? _diag->pluginVersionString : "unknown",
                _diag->pluginAdapterLuidHigh,
                _diag->pluginAdapterLuidLow);

            const bool pluginLuidKnown = _diag->pluginAdapterLuidLow != 0 || _diag->pluginAdapterLuidHigh != 0;
            const bool layerLuidKnown = _adapterLuid.LowPart != 0 || _adapterLuid.HighPart != 0;
            if (pluginLuidKnown && layerLuidKnown &&
                (_diag->pluginAdapterLuidLow != static_cast<uint32_t>(_adapterLuid.LowPart) ||
                 _diag->pluginAdapterLuidHigh != _adapterLuid.HighPart)) {
                ErrorLog("GPU MISMATCH: OBS renders on LUID %08x:%08x but game mirror is on %08x:%08x\n",
                         _diag->pluginAdapterLuidHigh,
                         _diag->pluginAdapterLuidLow,
                         _adapterLuid.HighPart,
                         _adapterLuid.LowPart);
            }
        }
    }

    void D3D11Mirror::noteSourceAcquire(bool acquired) {
        if (acquired) {
            if (_acquireTimeoutWarned)
                Log("Shared texture acquire recovered after %u skipped updates\n", _acquireTimeoutStreak);
            _acquireTimeoutStreak = 0;
            _acquireTimeoutWarned = false;
            return;
        }
        ++_acquireTimeoutStreak;
        if (!_acquireTimeoutWarned && _acquireTimeoutStreak >= 90) {
            _acquireTimeoutWarned = true;
            ErrorLog("Mirror skipped %u consecutive updates waiting for keyed mutex\n", _acquireTimeoutStreak);
        }
    }

    uint32_t D3D11Mirror::getEyeIndex() const {
        return _initialized ? std::min(_pMirrorSurfaceData->eyeIndex.load(), 2u) : 0u;
    }

    bool D3D11Mirror::mirrorQuadLayers() const {
        return _initialized && _pMirrorSurfaceData->mirrorQuadLayers.load(std::memory_order_relaxed) != 0;
    }

    bool D3D11Mirror::createMirrorSurface() {
        Log("Mapping mirror IPC surface '%ls' (%u bytes)\n",
            obs_mirror_ipc::kSharedMemoryName,
            static_cast<uint32_t>(sizeof(MirrorSurfaceData)));
        _mapFile = CreateFileMappingW(INVALID_HANDLE_VALUE,
                                      nullptr,
                                      PAGE_READWRITE,
                                      0,
                                      sizeof(MirrorSurfaceData),
                                      obs_mirror_ipc::kSharedMemoryName);
        const DWORD createError = GetLastError();
        if (!_mapFile) {
            Log("Could not create file mapping object (%lu)\n", createError);
            return false;
        }
        const bool created = createError != ERROR_ALREADY_EXISTS;
        _pMirrorSurfaceData = static_cast<MirrorSurfaceData*>(
            MapViewOfFile(_mapFile, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(MirrorSurfaceData)));
        if (!_pMirrorSurfaceData) {
            Log("Could not map view of file (%lu)\n", GetLastError());
            CloseHandle(_mapFile);
            _mapFile = nullptr;
            return false;
        }
        _diag = &_pMirrorSurfaceData->diagnostics;
        if (created) {
            new (_pMirrorSurfaceData) MirrorSurfaceData();
        }
        publishLayerDiagnostics();
        return true;
    }

    void D3D11Mirror::publishLayerDiagnostics() {
        if (!_diag)
            return;
        _diag->layerDiagVersion = obs_mirror_ipc::kDiagnosticsVersion;
        _diag->layerPid = GetCurrentProcessId();
        _diag->layerAdapterLuidLow = static_cast<uint32_t>(_adapterLuid.LowPart);
        _diag->layerAdapterLuidHigh = _adapterLuid.HighPart;
        strncpy_s(_diag->layerVersionString, layer_OpenXRMirrorLite::VersionString.c_str(), _TRUNCATE);
        _diag->layerMagic = obs_mirror_ipc::kDiagnosticsMagic;
    }

    void D3D11Mirror::setApplicationInfo(const char* applicationName) {
        if (!_diag || !applicationName)
            return;
        strncpy_s(_diag->applicationName, applicationName, _TRUNCATE);
    }

} // namespace Mirror
