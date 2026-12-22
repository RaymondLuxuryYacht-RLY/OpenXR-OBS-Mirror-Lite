// MIT License
// Copyright (c) 2022 Matthieu Bucchianeri

#include "pch.h"

#include "layer.h"
#include "log.h"
#include "util.h"
#include "dx11mirror.h"

namespace {

#define CHECK_DX(expression)                                                                                           \
    do {                                                                                                               \
        HRESULT res = (expression);                                                                                    \
        if (FAILED(res)) {                                                                                             \
            Log("DX Call failed with: 0x%08x\n", res);                                                                 \
            Log("CHECK_DX failed on: " #expression "\n");                                                              \
        }                                                                                                              \
    } while (0)

    using namespace layer_OpenXRMirrorLite;
    using namespace layer_OpenXRMirrorLite::log;
    using namespace DirectX;
    using namespace Mirror;

    constexpr DWORD kAcquireTimeoutMs = 8;

    class UniqueHandle {
      public:
        UniqueHandle() = default;
        explicit UniqueHandle(HANDLE handle) : _handle(handle) {}
        UniqueHandle(UniqueHandle&& other) noexcept : _handle(other._handle) {
            other._handle = nullptr;
        }
        UniqueHandle& operator=(UniqueHandle&& other) noexcept {
            if (this != &other) {
                reset(other._handle);
                other._handle = nullptr;
            }
            return *this;
        }
        UniqueHandle(const UniqueHandle&) = delete;
        UniqueHandle& operator=(const UniqueHandle&) = delete;
        ~UniqueHandle() {
            reset();
        }

        void reset(HANDLE handle = nullptr) {
            if (_handle)
                CloseHandle(_handle);
            _handle = handle;
        }

        HANDLE get() const {
            return _handle;
        }

        explicit operator bool() const {
            return _handle != nullptr;
        }

      private:
        HANDLE _handle = nullptr;
    };

    bool WaitForFence(ID3D12Fence* fence, UINT64 completionValue, HANDLE waitEvent) {
        if (fence->GetCompletedValue() >= completionValue)
            return true;
        if (FAILED(fence->SetEventOnCompletion(completionValue, waitEvent)))
            return false;
        return WaitForSingleObject(waitEvent, 1000) == WAIT_OBJECT_0;
    }

    bool fovNearEqual(const XrFovf& a, const XrFovf& b) {
        return XMScalarNearEqual(a.angleLeft, b.angleLeft, 0.001f) &&
               XMScalarNearEqual(a.angleRight, b.angleRight, 0.001f) &&
               XMScalarNearEqual(a.angleUp, b.angleUp, 0.001f) &&
               XMScalarNearEqual(a.angleDown, b.angleDown, 0.001f);
    }

    D3D12_RESOURCE_BARRIER makeTransition(ID3D12Resource* resource,
                                          D3D12_RESOURCE_STATES before,
                                          D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        barrier.Transition.pResource = resource;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = after;
        return barrier;
    }

    class OpenXrLayer : public layer_OpenXRMirrorLite::OpenXrApi {
      public:
        OpenXrLayer() = default;
        ~OpenXrLayer() override = default;

        XrResult xrCreateInstance(const XrInstanceCreateInfo* createInfo) override {
            if (createInfo->type != XR_TYPE_INSTANCE_CREATE_INFO)
                return XR_ERROR_VALIDATION_FAILURE;

            OpenXrApi::xrCreateInstance(createInfo);

            XrInstanceProperties instanceProperties{XR_TYPE_INSTANCE_PROPERTIES};
            CHECK_XRCMD(xrGetInstanceProperties(GetXrInstance(), &instanceProperties));
            char runtimeBuf[192];
            snprintf(runtimeBuf,
                     sizeof(runtimeBuf),
                     "%s %u.%u.%u",
                     instanceProperties.runtimeName,
                     static_cast<unsigned>(XR_VERSION_MAJOR(instanceProperties.runtimeVersion)),
                     static_cast<unsigned>(XR_VERSION_MINOR(instanceProperties.runtimeVersion)),
                     static_cast<unsigned>(XR_VERSION_PATCH(instanceProperties.runtimeVersion)));
            Log("Application: %s\n", GetApplicationName().c_str());
            Log("Using OpenXR runtime: %s\n", runtimeBuf);
            return XR_SUCCESS;
        }

        XrResult xrCreateSession(XrInstance instance,
                                 const XrSessionCreateInfo* createInfo,
                                 XrSession* session) override {
            Log("xrCreateSession\n");
            if (createInfo->type != XR_TYPE_SESSION_CREATE_INFO)
                return XR_ERROR_VALIDATION_FAILURE;

            XrStructureType boundApi = XR_TYPE_UNKNOWN;
            const auto* entry = reinterpret_cast<const XrBaseInStructure*>(createInfo->next);
            while (entry) {
                if (entry->type == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR) {
                    boundApi = entry->type;
                    const auto* b = reinterpret_cast<const XrGraphicsBindingD3D11KHR*>(entry);
                    _d3d11Device = b->device;
                    _d3d11Device->GetImmediateContext(_d3d11Context.ReleaseAndGetAddressOf());
                } else if (entry->type == XR_TYPE_GRAPHICS_BINDING_D3D12_KHR) {
                    boundApi = entry->type;
                    const auto* b = reinterpret_cast<const XrGraphicsBindingD3D12KHR*>(entry);
                    _d3d12Device = b->device;
                    _d3d12CommandQueue = b->queue;
                }
                entry = entry->next;
            }

            if (boundApi != XR_TYPE_UNKNOWN) {
                _xrGraphicsAPI = boundApi;
                Log("Graphics binding: %s\n", boundApi == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR ? "D3D11" : "D3D12");
            } else {
                Log("No D3D11/D3D12 graphics binding found; mirroring disabled for this session\n");
            }

            const XrResult result = OpenXrApi::xrCreateSession(instance, createInfo, session);
            if (XR_SUCCEEDED(result)) {
                Session newSession;
                newSession._xrSession = *session;
                _sessions.insert_or_assign(*session, newSession);

                if (boundApi != XR_TYPE_UNKNOWN)
                    ensureMirror();

                XrSystemId xrSystem = XR_NULL_SYSTEM_ID;
                XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
                systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
                CHECK_XRCMD(xrGetSystem(instance, &systemInfo, &xrSystem));

                uint32_t viewCount = 0;
                CHECK_XRCMD(xrEnumerateViewConfigurationViews(
                    instance, xrSystem, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &viewCount, nullptr));

                _xrViewsList = std::vector<XrViewConfigurationView>(viewCount, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
                CHECK_XRCMD(xrEnumerateViewConfigurationViews(instance,
                                                              xrSystem,
                                                              XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                              viewCount,
                                                              &viewCount,
                                                              _xrViewsList.data()));
            }
            return result;
        }

        XrResult xrDestroySession(XrSession session) override {
            Log("xrDestroySession\n");
            const XrResult result = OpenXrApi::xrDestroySession(session);
            if (XR_SUCCEEDED(result) && isSessionHandled(session)) {
                for (auto it = _swapchains.begin(); it != _swapchains.end();) {
                    if (it->second._xrSession == session) {
                        if (_mirror)
                            _mirror->removeSwapchain(it->first);
                        it = _swapchains.erase(it);
                    } else {
                        ++it;
                    }
                }
                _sessions.erase(session);

                if (_sessions.empty()) {
                    if (_mirror)
                        _mirror->clearSpaces();
                    _projectionViews.clear();
                    _lastMirroredExtent = {0, 0};
                    _aer = {};
                    _d3d11Context.Reset();
                    _d3d11Device = nullptr;
                    _d3d12Device = nullptr;
                    _d3d12CommandQueue = nullptr;
                    _xrGraphicsAPI = XR_TYPE_UNKNOWN;
                }
            }
            return result;
        }

        XrResult xrCreateSwapchain(XrSession session,
                                   const XrSwapchainCreateInfo* createInfo,
                                   XrSwapchain* swapchain) override {
            if (createInfo->type != XR_TYPE_SWAPCHAIN_CREATE_INFO)
                return XR_ERROR_VALIDATION_FAILURE;

            const bool handled = isSessionHandled(session);
            if (handled) {
                Log("Creating swapchain %ux%u array=%u mips=%u samples=%u format=%lld usage=0x%llx\n",
                    createInfo->width,
                    createInfo->height,
                    createInfo->arraySize,
                    createInfo->mipCount,
                    createInfo->sampleCount,
                    static_cast<long long>(createInfo->format),
                    static_cast<unsigned long long>(createInfo->usageFlags));
            }

            const XrResult result = OpenXrApi::xrCreateSwapchain(session, createInfo, swapchain);
            if (handled && XR_SUCCEEDED(result)) {
                Swapchain sc;
                sc._xrSwapchain = *swapchain;
                sc._xrSession = session;
                sc._createInfo = *createInfo;
                _swapchains.insert_or_assign(*swapchain, std::move(sc));
            }
            return result;
        }

        XrResult xrDestroySwapchain(XrSwapchain swapchain) override {
            const XrResult result = OpenXrApi::xrDestroySwapchain(swapchain);
            if (XR_SUCCEEDED(result) && isSwapchainHandled(swapchain)) {
                if (_mirror)
                    _mirror->removeSwapchain(swapchain);
                _swapchains.erase(swapchain);
            }
            return result;
        }

        XrResult xrEnumerateSwapchainImages(XrSwapchain swapchain,
                                            uint32_t imageCapacityInput,
                                            uint32_t* imageCountOutput,
                                            XrSwapchainImageBaseHeader* images) override {
            if (!isSwapchainHandled(swapchain) || imageCapacityInput == 0) {
                return OpenXrApi::xrEnumerateSwapchainImages(swapchain, imageCapacityInput, imageCountOutput, images);
            }

            auto& swapchainState = _swapchains[swapchain];
            const XrResult result =
                OpenXrApi::xrEnumerateSwapchainImages(swapchain, imageCapacityInput, imageCountOutput, images);
            if (XR_SUCCEEDED(result) && _mirror && _mirror->initialized()) {
                Mirror::DxgiFormatInfo formatInfo{};
                const bool knownFormat =
                    Mirror::GetFormatInfo(static_cast<DXGI_FORMAT>(swapchainState._createInfo.format), formatInfo);
                const bool colorAttachment =
                    (swapchainState._createInfo.usageFlags & XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT) != 0;
                const bool mirrorable = knownFormat && formatInfo.bpc <= 10 && colorAttachment;

                if (!swapchainState._mirrorDecisionLogged) {
                    swapchainState._mirrorDecisionLogged = true;
                    if (mirrorable) {
                        Log("Mirroring swapchain %p: %ux%u format %lld array %u\n",
                            swapchain,
                            swapchainState._createInfo.width,
                            swapchainState._createInfo.height,
                            static_cast<long long>(swapchainState._createInfo.format),
                            swapchainState._createInfo.arraySize);
                    } else {
                        Log("NOT mirroring swapchain %p (known=%d bpc=%d colorAttachment=%d format=%lld)\n",
                            swapchain,
                            knownFormat ? 1 : 0,
                            formatInfo.bpc,
                            colorAttachment ? 1 : 0,
                            static_cast<long long>(swapchainState._createInfo.format));
                    }
                }

                if (mirrorable) {
                    if (_xrGraphicsAPI == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR) {
                        swapchainState._dx11SurfaceImages.resize(*imageCountOutput);
                        for (uint32_t i = 0; i < *imageCountOutput; ++i) {
                            swapchainState._dx11SurfaceImages[i] =
                                reinterpret_cast<XrSwapchainImageD3D11KHR*>(images)[i];
                        }
                        if (swapchainState._dx11LastTexture) {
                            D3D11_TEXTURE2D_DESC srcDesc{};
                            swapchainState._dx11LastTexture->GetDesc(&srcDesc);
                            if (srcDesc.Width != swapchainState._createInfo.width ||
                                srcDesc.Height != swapchainState._createInfo.height ||
                                srcDesc.ArraySize != swapchainState._createInfo.arraySize ||
                                srcDesc.Format != static_cast<DXGI_FORMAT>(swapchainState._createInfo.format)) {
                                swapchainState._dx11LastTexture = nullptr;
                                swapchainState._dx11KeyedMutex = nullptr;
                            }
                        }
                        if (!swapchainState._dx11LastTexture) {
                            D3D11_TEXTURE2D_DESC desc{};
                            desc.Width = swapchainState._createInfo.width;
                            desc.Height = swapchainState._createInfo.height;
                            desc.MipLevels = 1;
                            desc.ArraySize = swapchainState._createInfo.arraySize;
                            desc.Format = static_cast<DXGI_FORMAT>(swapchainState._createInfo.format);
                            desc.SampleDesc.Count = 1;
                            desc.Usage = D3D11_USAGE_DEFAULT;
                            desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
                            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

                            CHECK_DX(_d3d11Device->CreateTexture2D(
                                &desc, nullptr, swapchainState._dx11LastTexture.ReleaseAndGetAddressOf()));

                            swapchainState._dx11KeyedMutex.Reset();
                            if (swapchainState._dx11LastTexture) {
                                swapchainState._dx11LastTexture.As(&swapchainState._dx11KeyedMutex);
                                _mirror->createSharedMirrorTexture(swapchain, swapchainState._dx11LastTexture);
                            }
                        }
                    } else if (_xrGraphicsAPI == XR_TYPE_GRAPHICS_BINDING_D3D12_KHR) {
                        swapchainState._frameFenceEvents.clear();
                        swapchainState._frameFences.clear();
                        swapchainState._fenceValues.clear();
                        swapchainState._dx12SurfaceImages.resize(*imageCountOutput);
                        swapchainState._commandAllocators.resize(*imageCountOutput);
                        swapchainState._commandLists.resize(*imageCountOutput);
                        swapchainState._frameFenceEvents.resize(*imageCountOutput);
                        swapchainState._frameFences.resize(*imageCountOutput);
                        swapchainState._fenceValues.resize(*imageCountOutput);

                        for (uint32_t i = 0; i < *imageCountOutput; ++i) {
                            swapchainState._dx12SurfaceImages[i] =
                                reinterpret_cast<XrSwapchainImageD3D12KHR*>(images)[i];
                            swapchainState._frameFenceEvents[i].reset(CreateEvent(nullptr, FALSE, FALSE, nullptr));
                            swapchainState._fenceValues[i] = 0;
                            CHECK_DX(_d3d12Device->CreateFence(
                                0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&swapchainState._frameFences[i])));
                            CHECK_DX(_d3d12Device->CreateCommandAllocator(
                                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&swapchainState._commandAllocators[i])));
                            CHECK_DX(_d3d12Device->CreateCommandList(0,
                                                                     D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                                     swapchainState._commandAllocators[i].Get(),
                                                                     nullptr,
                                                                     IID_PPV_ARGS(&swapchainState._commandLists[i])));
                            if (swapchainState._commandLists[i])
                                swapchainState._commandLists[i]->Close();
                        }
                        if (swapchainState._dx12LastTexture) {
                            D3D12_RESOURCE_DESC srcDesc = swapchainState._dx12LastTexture->GetDesc();
                            if (srcDesc.Width != swapchainState._createInfo.width ||
                                srcDesc.Height != swapchainState._createInfo.height ||
                                srcDesc.DepthOrArraySize != swapchainState._createInfo.arraySize ||
                                srcDesc.Format != static_cast<DXGI_FORMAT>(swapchainState._createInfo.format)) {
                                swapchainState._dx12LastTexture = nullptr;
                            }
                        }
                        if (!swapchainState._dx12LastTexture) {
                            D3D12_RESOURCE_DESC d3d12TextureDesc{};
                            d3d12TextureDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                            d3d12TextureDesc.Width = swapchainState._createInfo.width;
                            d3d12TextureDesc.Height = swapchainState._createInfo.height;
                            d3d12TextureDesc.DepthOrArraySize =
                                static_cast<UINT16>(swapchainState._createInfo.arraySize);
                            d3d12TextureDesc.MipLevels = 1;
                            d3d12TextureDesc.Format = static_cast<DXGI_FORMAT>(swapchainState._createInfo.format);
                            d3d12TextureDesc.SampleDesc.Count = 1;
                            d3d12TextureDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
                            d3d12TextureDesc.Flags =
                                D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;

                            D3D12_HEAP_PROPERTIES heapProperties{};
                            heapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;

                            D3D12_CLEAR_VALUE clearValue{};
                            clearValue.Format = d3d12TextureDesc.Format;

                            CHECK_DX(
                                _d3d12Device->CreateCommittedResource(&heapProperties,
                                                                      D3D12_HEAP_FLAG_SHARED,
                                                                      &d3d12TextureDesc,
                                                                      D3D12_RESOURCE_STATE_COMMON,
                                                                      &clearValue,
                                                                      IID_PPV_ARGS(&swapchainState._dx12LastTexture)));
                            if (!swapchainState._dx12LastTexture)
                                return result;

                            swapchainState._sharedHandle.reset();
                            HANDLE sharedHandle = nullptr;
                            CHECK_DX(_d3d12Device->CreateSharedHandle(swapchainState._dx12LastTexture.Get(),
                                                                      nullptr,
                                                                      GENERIC_ALL,
                                                                      nullptr,
                                                                      &sharedHandle));
                            if (!sharedHandle) {
                                swapchainState._dx12LastTexture = nullptr;
                                return result;
                            }
                            swapchainState._sharedHandle.reset(sharedHandle);

                            swapchainState._copyFence.Reset();
                            swapchainState._copyFenceHandle.reset();
                            swapchainState._copyFenceValue = 0;
                            if (SUCCEEDED(_d3d12Device->CreateFence(
                                    0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&swapchainState._copyFence)))) {
                                HANDLE fenceHandle = nullptr;
                                if (SUCCEEDED(_d3d12Device->CreateSharedHandle(
                                        swapchainState._copyFence.Get(), nullptr, GENERIC_ALL, nullptr, &fenceHandle))) {
                                    swapchainState._copyFenceHandle.reset(fenceHandle);
                                } else {
                                    swapchainState._copyFence.Reset();
                                }
                            }

                            _mirror->createSharedMirrorTexture(
                                swapchain, swapchainState._sharedHandle.get(), swapchainState._copyFenceHandle.get());
                        }
                    }
                }
            } else {
                if (_xrGraphicsAPI == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR)
                    swapchainState._dx11SurfaceImages.clear();
                else if (_xrGraphicsAPI == XR_TYPE_GRAPHICS_BINDING_D3D12_KHR)
                    swapchainState._dx12SurfaceImages.clear();
            }

            return result;
        }

        XrResult xrAcquireSwapchainImage(XrSwapchain swapchain,
                                         const XrSwapchainImageAcquireInfo* acquireInfo,
                                         uint32_t* index) override {
            if (acquireInfo && acquireInfo->type != XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO)
                return XR_ERROR_VALIDATION_FAILURE;

            const XrResult result = OpenXrApi::xrAcquireSwapchainImage(swapchain, acquireInfo, index);
            if (XR_SUCCEEDED(result) && isSwapchainHandled(swapchain)) {
                auto& swapchainState = _swapchains[swapchain];
                swapchainState._acquiredIndices.push_back(*index);
                swapchainState._lastAcquiredIndex = *index;
            }
            return result;
        }

        XrResult updateSwapChainImages(XrSwapchain swapchain,
                                       const XrSwapchainImageReleaseInfo* releaseInfo,
                                       bool doXRcall) {
            if (_mirror && _mirror->enabled() && isSwapchainHandled(swapchain)) {
                Swapchain& swapchainState = _swapchains[swapchain];
                uint32_t idx = UINT32_MAX;
                if (doXRcall) {
                    if (!swapchainState._acquiredIndices.empty())
                        idx = swapchainState._acquiredIndices.front();
                } else {
                    idx = swapchainState._lastAcquiredIndex;
                }

                if (_xrGraphicsAPI == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR &&
                    idx < swapchainState._dx11SurfaceImages.size()) {
                    auto* textPtr = swapchainState._dx11SurfaceImages[idx].texture;
                    if (swapchainState._dx11LastTexture) {
                        bool acquired = true;
                        if (swapchainState._dx11KeyedMutex)
                            acquired = swapchainState._dx11KeyedMutex->AcquireSync(0, kAcquireTimeoutMs) == S_OK;
                        if (acquired) {
                            copyMipZero(swapchainState, textPtr);
                            if (swapchainState._dx11KeyedMutex)
                                swapchainState._dx11KeyedMutex->ReleaseSync(0);
                            swapchainState._lastCopiedIndex = idx;
                        }
                        noteMirrorCopyResult(swapchainState, acquired, "keyed mutex timeout");
                    }
                } else if (_xrGraphicsAPI == XR_TYPE_GRAPHICS_BINDING_D3D12_KHR &&
                           idx < swapchainState._dx12SurfaceImages.size()) {
                    auto* textPtr = swapchainState._dx12SurfaceImages[idx].texture;
                    if (swapchainState._dx12LastTexture && swapchainState._commandLists[idx] &&
                        swapchainState._commandAllocators[idx] && swapchainState._frameFences[idx]) {
                        if (WaitForFence(swapchainState._frameFences[idx].Get(),
                                         swapchainState._fenceValues[idx],
                                         swapchainState._frameFenceEvents[idx].get())) {
                            swapchainState._commandAllocators[idx]->Reset();
                            swapchainState._commandLists[idx]->Reset(swapchainState._commandAllocators[idx].Get(),
                                                                     nullptr);
                            copyMipZero(swapchainState, swapchainState._commandLists[idx].Get(), textPtr);
                            swapchainState._commandLists[idx]->Close();
                            ID3D12CommandList* set[] = {swapchainState._commandLists[idx].Get()};
                            _d3d12CommandQueue->ExecuteCommandLists(1, set);

                            if (swapchainState._copyFence) {
                                const UINT64 copyValue = ++swapchainState._copyFenceValue;
                                _d3d12CommandQueue->Signal(swapchainState._copyFence.Get(), copyValue);
                                _mirror->notifyFenceValue(swapchain, copyValue);
                            }
                            swapchainState._lastCopiedIndex = idx;
                            noteMirrorCopyResult(swapchainState, true, nullptr);
                        } else {
                            noteMirrorCopyResult(swapchainState, false, "fence wait timed out");
                        }
                    }
                }
            }

            XrResult result{XR_SUCCESS};
            if (doXRcall) {
                result = OpenXrApi::xrReleaseSwapchainImage(swapchain, releaseInfo);
                if (XR_SUCCEEDED(result) && isSwapchainHandled(swapchain)) {
                    auto& acquiredIndices = _swapchains[swapchain]._acquiredIndices;
                    if (!acquiredIndices.empty())
                        acquiredIndices.pop_front();
                }
            }

            if (_mirror && _mirror->enabled() && isSwapchainHandled(swapchain) &&
                _xrGraphicsAPI == XR_TYPE_GRAPHICS_BINDING_D3D12_KHR) {
                auto& swapchainState = _swapchains[swapchain];
                const uint32_t idx = swapchainState._lastCopiedIndex;
                if (idx < swapchainState._dx12SurfaceImages.size() && swapchainState._frameFences[idx]) {
                    const auto fenceValue = ++_currentFenceValue;
                    _d3d12CommandQueue->Signal(swapchainState._frameFences[idx].Get(), fenceValue);
                    swapchainState._fenceValues[idx] = fenceValue;
                }
            }
            return result;
        }

        XrResult xrReleaseSwapchainImage(XrSwapchain swapchain,
                                         const XrSwapchainImageReleaseInfo* releaseInfo) override {
            return updateSwapChainImages(swapchain, releaseInfo, true);
        }

        XrResult xrLocateViews(XrSession session,
                               const XrViewLocateInfo* viewLocateInfo,
                               XrViewState* viewState,
                               uint32_t viewCapacityInput,
                               uint32_t* viewCountOutput,
                               XrView* views) override {
            XrResult res =
                OpenXrApi::xrLocateViews(session, viewLocateInfo, viewState, viewCapacityInput, viewCountOutput, views);

            if (_mirror && _mirror->enabled() && XR_SUCCEEDED(res)) {
                auto siPtr = _mirror->getSpaceInfo(viewLocateInfo->space);
                if (views && !siPtr && !_untrackedViewSpaceLogged) {
                    _untrackedViewSpaceLogged = true;
                    Log("xrLocateViews uses untracked space %p\n", viewLocateInfo->space);
                }
                if (views && siPtr && viewCountOutput && viewCapacityInput >= *viewCountOutput) {
                    if (_projectionViews.size() != *viewCountOutput) {
                        _projectionViews.resize(*viewCountOutput, {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW});
                    }
                    for (uint32_t nView = 0; nView < *viewCountOutput; nView++) {
                        _projectionViews[nView].fov = views[nView].fov;
                        XrPosef pose = views[nView].pose;
                        if ((viewState->viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) == 0)
                            pose.orientation = XrQuaternionf{0, 0, 0, 1};
                        if ((viewState->viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) == 0)
                            pose.position = XrVector3f{0, 1.5f, 0};
                        _projectionViews[nView].pose = pose;
                    }
                }
            }
            return res;
        }

        XrResult xrCreateReferenceSpace(XrSession session,
                                        const XrReferenceSpaceCreateInfo* createInfo,
                                        XrSpace* space) override {
            XrResult res = OpenXrApi::xrCreateReferenceSpace(session, createInfo, space);
            if (_mirror && XR_SUCCEEDED(res))
                _mirror->addSpace(*space, createInfo);
            return res;
        }

        XrResult xrDestroySpace(XrSpace space) override {
            XrResult res = OpenXrApi::xrDestroySpace(space);
            if (_mirror && XR_SUCCEEDED(res))
                _mirror->removeSpace(space);
            return res;
        }

        XrResult xrBeginFrame(XrSession session, const XrFrameBeginInfo* frameBeginInfo) override {
            if (_mirror)
                _mirror->flush();
            return OpenXrApi::xrBeginFrame(session, frameBeginInfo);
        }

        XrResult xrEndFrame(XrSession session, const XrFrameEndInfo* frameEndInfo) override {
            if (frameEndInfo->type != XR_TYPE_FRAME_END_INFO)
                return XR_ERROR_VALIDATION_FAILURE;

            if (_mirror) {
                _mirror->checkOBSRunning();

                MirrorOutcome outcome = MirrorOutcome::Unset;
                if (isSessionHandled(session)) {
                    if (!_mirror->initialized())
                        outcome = MirrorOutcome::MirrorUnavailable;
                    else if (!_mirror->enabled())
                        outcome = MirrorOutcome::WaitingForObs;
                    else if (_projectionViews.empty() || _xrViewsList.empty())
                        outcome = MirrorOutcome::NoViewData;
                    else
                        outcome = MirrorOutcome::NoProjectionLayer;
                }

                if (outcome >= MirrorOutcome::NoProjectionLayer) {
                    const XrCompositionLayerProjectionView* projView = &_projectionViews[0];
                    const XrCompositionLayerProjection* projLayer = nullptr;
                    uint32_t activeEyeIndex = 0;

                    _projectionViews[0].subImage.imageRect.offset = {0, 0};
                    if (_lastMirroredExtent.width > 0 && _lastMirroredExtent.height > 0) {
                        _projectionViews[0].subImage.imageRect.extent = _lastMirroredExtent;
                    } else {
                        _projectionViews[0].subImage.imageRect.extent.width =
                            static_cast<int32_t>(_xrViewsList[0].recommendedImageRectWidth);
                        _projectionViews[0].subImage.imageRect.extent.height =
                            static_cast<int32_t>(_xrViewsList[0].recommendedImageRectHeight);
                    }

                    const bool includeQuadLayers = _mirror->mirrorQuadLayers();
                    bool holdPublish = false;
                    const uint32_t count = frameEndInfo->layerCount;

                    for (uint32_t i = 0; i < count; ++i) {
                        const XrCompositionLayerBaseHeader* hdr = frameEndInfo->layers[i];
                        if (!hdr)
                            continue;
                        if (hdr->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                            const bool firstProjectionLayer = !projLayer;
                            projLayer = reinterpret_cast<const XrCompositionLayerProjection*>(hdr);
                            const bool stereo = projLayer->viewCount >= 2;
                            const bool bothEyes =
                                stereo && _mirror->getEyeIndex() >= 2 && _projectionViews.size() >= 2;

                            if (projLayer->viewCount >= 1) {
                                if (!bothEyes) {
                                    uint32_t eyeIndex = _mirror->getEyeIndex();
                                    if (eyeIndex >= projLayer->viewCount)
                                        eyeIndex = 0;
                                    activeEyeIndex = eyeIndex;
                                    projView = &projLayer->views[eyeIndex];

                                    if (firstProjectionLayer)
                                        holdPublish = !trackAlternateEyeRendering(*projView, eyeIndex);

                                    if (holdPublish) {
                                        outcome = std::max(outcome, MirrorOutcome::Mirroring);
                                    } else if (isSwapchainHandled(projView->subImage.swapchain)) {
                                        auto& swapchainState = _swapchains[projView->subImage.swapchain];
                                        if (swapchainState._dx11LastTexture || swapchainState._dx12LastTexture) {
                                            const XrFovf& mirrorFov = eyeIndex < _projectionViews.size()
                                                                          ? _projectionViews[eyeIndex].fov
                                                                          : _projectionViews[0].fov;
                                            _lastMirroredExtent = projView->subImage.imageRect.extent;
                                            const bool drew = _mirror->Blend(
                                                projView,
                                                mirrorFov,
                                                static_cast<DXGI_FORMAT>(swapchainState._createInfo.format),
                                                projLayer->space,
                                                frameEndInfo->displayTime);
                                            outcome = std::max(
                                                outcome, drew ? MirrorOutcome::Mirroring : MirrorOutcome::DrawFailed);
                                        } else {
                                            outcome = std::max(outcome, MirrorOutcome::TextureNotReady);
                                        }
                                    } else {
                                        outcome = std::max(outcome, MirrorOutcome::SwapchainNotTracked);
                                    }
                                } else {
                                    activeEyeIndex = 0;
                                    projView = &projLayer->views[0];
                                    const XrCompositionLayerProjectionView* projView2 = &projLayer->views[1];
                                    if (isSwapchainHandled(projView->subImage.swapchain) &&
                                        isSwapchainHandled(projView2->subImage.swapchain)) {
                                        auto& swapchainState = _swapchains[projView->subImage.swapchain];
                                        auto& swapchainState2 = _swapchains[projView2->subImage.swapchain];
                                        if ((swapchainState._dx11LastTexture || swapchainState._dx12LastTexture) &&
                                            (swapchainState2._dx11LastTexture || swapchainState2._dx12LastTexture)) {
                                            _lastMirroredExtent = projView->subImage.imageRect.extent;
                                            const bool drew = _mirror->Blend(
                                                projView,
                                                _projectionViews[0].fov,
                                                projView2,
                                                _projectionViews[1].fov,
                                                static_cast<DXGI_FORMAT>(swapchainState._createInfo.format),
                                                projLayer->space,
                                                frameEndInfo->displayTime);
                                            outcome = std::max(
                                                outcome, drew ? MirrorOutcome::Mirroring : MirrorOutcome::DrawFailed);
                                        } else {
                                            outcome = std::max(outcome, MirrorOutcome::TextureNotReady);
                                        }
                                    } else {
                                        outcome = std::max(outcome, MirrorOutcome::SwapchainNotTracked);
                                    }
                                }
                            }
                        } else if (hdr->type == XR_TYPE_COMPOSITION_LAYER_QUAD && includeQuadLayers && !holdPublish) {
                            const auto* quadLayer = reinterpret_cast<const XrCompositionLayerQuad*>(hdr);
                            if (isSwapchainHandled(quadLayer->subImage.swapchain)) {
                                auto& swapchainState = _swapchains[quadLayer->subImage.swapchain];
                                if (swapchainState._lastAcquiredIndex != swapchainState._lastCopiedIndex) {
                                    updateSwapChainImages(quadLayer->subImage.swapchain, nullptr, false);
                                }
                                if ((swapchainState._dx11LastTexture || swapchainState._dx12LastTexture) && projView) {
                                    const XrFovf& quadFov = activeEyeIndex < _projectionViews.size()
                                                                ? _projectionViews[activeEyeIndex].fov
                                                                : _projectionViews[0].fov;
                                    _mirror->Blend(projView,
                                                   quadFov,
                                                   quadLayer,
                                                   projLayer ? projLayer->space : XR_NULL_HANDLE,
                                                   frameEndInfo->displayTime);
                                }
                            }
                        }
                    }

                    if (!holdPublish)
                        _mirror->copyToMirror();
                }

                if (outcome != MirrorOutcome::Unset)
                    noteMirrorOutcome(outcome);
            }

            return OpenXrApi::xrEndFrame(session, frameEndInfo);
        }

      private:
        struct Session {
            XrSession _xrSession{XR_NULL_HANDLE};
        };

        struct Swapchain {
            XrSwapchain _xrSwapchain{XR_NULL_HANDLE};
            XrSession _xrSession{XR_NULL_HANDLE};
            XrSwapchainCreateInfo _createInfo{};
            std::vector<XrSwapchainImageD3D11KHR> _dx11SurfaceImages;
            std::vector<XrSwapchainImageD3D12KHR> _dx12SurfaceImages;
            std::deque<uint32_t> _acquiredIndices;
            uint32_t _lastAcquiredIndex = UINT32_MAX;
            uint32_t _lastCopiedIndex = UINT32_MAX;
            ComPtr<ID3D11Texture2D> _dx11LastTexture = nullptr;
            ComPtr<IDXGIKeyedMutex> _dx11KeyedMutex = nullptr;
            ComPtr<ID3D12Resource> _dx12LastTexture = nullptr;
            std::vector<ComPtr<ID3D12GraphicsCommandList>> _commandLists;
            std::vector<ComPtr<ID3D12CommandAllocator>> _commandAllocators;
            std::vector<UniqueHandle> _frameFenceEvents;
            std::vector<ComPtr<ID3D12Fence>> _frameFences;
            std::vector<UINT64> _fenceValues;
            UniqueHandle _sharedHandle;
            ComPtr<ID3D12Fence> _copyFence = nullptr;
            UniqueHandle _copyFenceHandle;
            UINT64 _copyFenceValue = 0;
            bool _mirrorDecisionLogged = false;
            uint32_t _copySkipStreak = 0;
            bool _copySkipWarned = false;
        };

        void copyMipZero(const Swapchain& state, ID3D11Texture2D* source) {
            const uint32_t sourceMips = std::max(state._createInfo.mipCount, 1u);
            const uint32_t arraySize = std::max(state._createInfo.arraySize, 1u);
            for (uint32_t slice = 0; slice < arraySize; ++slice) {
                _d3d11Context->CopySubresourceRegion(state._dx11LastTexture.Get(),
                                                     D3D11CalcSubresource(0, slice, 1),
                                                     0,
                                                     0,
                                                     0,
                                                     source,
                                                     D3D11CalcSubresource(0, slice, sourceMips),
                                                     nullptr);
            }
        }

        // Spec-compliant D3D12 copy: OpenXR color-attachment swapchain images are in
        // D3D12_RESOURCE_STATE_RENDER_TARGET at xrReleaseSwapchainImage.
        void copyMipZero(const Swapchain& state, ID3D12GraphicsCommandList* commandList, ID3D12Resource* source) {
            const uint32_t sourceMips = std::max(state._createInfo.mipCount, 1u);
            const uint32_t arraySize = std::max(state._createInfo.arraySize, 1u);

            D3D12_RESOURCE_BARRIER preBarriers[2] = {
                makeTransition(source, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE),
                makeTransition(
                    state._dx12LastTexture.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
            };
            commandList->ResourceBarrier(2, preBarriers);

            for (uint32_t slice = 0; slice < arraySize; ++slice) {
                D3D12_TEXTURE_COPY_LOCATION destination{};
                destination.pResource = state._dx12LastTexture.Get();
                destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                destination.SubresourceIndex = slice;

                D3D12_TEXTURE_COPY_LOCATION origin{};
                origin.pResource = source;
                origin.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                origin.SubresourceIndex = slice * sourceMips;

                commandList->CopyTextureRegion(&destination, 0, 0, 0, &origin, nullptr);
            }

            D3D12_RESOURCE_BARRIER postBarriers[2] = {
                makeTransition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
                makeTransition(
                    state._dx12LastTexture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON),
            };
            commandList->ResourceBarrier(2, postBarriers);
        }

        // Alternate-eye rendering detection (for single-view AER mods)
        struct AlternateEyeState {
            XrVector3f _position[2]{};
            XrSwapchain _swapchain[2]{};
            uint32_t _arrayIndex[2]{};
            bool _seen[2] = {false, false};
            uint32_t _phase = 0;
            uint32_t _alternatingFrames = 0;
            uint32_t _steadyFrames = 0;
            uint32_t _heldFrames = 0;
            uint32_t _pinnedPhase = 0;
            bool _pinned = false;
        };

        static constexpr float kAerMinSeparation = 0.02f;
        static constexpr float kAerMaxSeparation = 0.25f;
        static constexpr float kAerPhaseRatio = 0.5f;
        static constexpr uint32_t kAerConfirmFrames = 20;
        static constexpr uint32_t kAerReleaseFrames = 30;
        static constexpr uint32_t kAerMaxHeldFrames = 3;

        static float poseDistance(const XrVector3f& a, const XrVector3f& b) {
            const float dx = a.x - b.x;
            const float dy = a.y - b.y;
            const float dz = a.z - b.z;
            return sqrtf(dx * dx + dy * dy + dz * dz);
        }

        bool matchesAlternateEyeSource(uint32_t phase, const XrCompositionLayerProjectionView& view) const {
            return _aer._swapchain[phase] == view.subImage.swapchain &&
                   _aer._arrayIndex[phase] == view.subImage.imageArrayIndex;
        }

        uint32_t pinnedAlternateEyePhase(uint32_t eyeIndex) const {
            if (eyeIndex < _projectionViews.size() && _aer._seen[0] && _aer._seen[1]) {
                const XrVector3f& located = _projectionViews[eyeIndex].pose.position;
                return poseDistance(_aer._position[0], located) <= poseDistance(_aer._position[1], located) ? 0u : 1u;
            }
            return _aer._phase;
        }

        bool trackAlternateEyeRendering(const XrCompositionLayerProjectionView& view, uint32_t eyeIndex) {
            const XrVector3f position = view.pose.position;
            const uint32_t other = 1 - _aer._phase;

            bool alternating = false;
            if (_aer._seen[_aer._phase]) {
                if (!matchesAlternateEyeSource(_aer._phase, view))
                    alternating = !_aer._seen[other] || matchesAlternateEyeSource(other, view);
                if (!alternating) {
                    const float sinceLast = poseDistance(position, _aer._position[_aer._phase]);
                    if (sinceLast >= kAerMinSeparation && sinceLast <= kAerMaxSeparation) {
                        alternating = !_aer._seen[other] ||
                                      poseDistance(position, _aer._position[other]) <= sinceLast * kAerPhaseRatio;
                    }
                }
            }

            const uint32_t phase = alternating ? other : _aer._phase;
            _aer._position[phase] = position;
            _aer._swapchain[phase] = view.subImage.swapchain;
            _aer._arrayIndex[phase] = view.subImage.imageArrayIndex;
            _aer._seen[phase] = true;
            _aer._phase = phase;

            if (alternating) {
                _aer._steadyFrames = 0;
                if (!_aer._pinned && ++_aer._alternatingFrames >= kAerConfirmFrames) {
                    _aer._pinned = true;
                    _aer._heldFrames = 0;
                    _aer._pinnedPhase = pinnedAlternateEyePhase(eyeIndex);
                    Log("Alternate-eye rendering detected; pinning recording to one eye\n");
                }
            } else {
                _aer._seen[other] = false;
                _aer._alternatingFrames = 0;
                if (_aer._pinned && ++_aer._steadyFrames >= kAerReleaseFrames) {
                    _aer._pinned = false;
                    Log("Alternate-eye rendering stopped; mirroring every frame again\n");
                }
            }

            bool publish = true;
            if (_aer._pinned && phase != _aer._pinnedPhase) {
                if (_aer._heldFrames < kAerMaxHeldFrames)
                    publish = false;
                else
                    _aer._pinnedPhase = phase;
            }
            _aer._heldFrames = publish ? 0 : _aer._heldFrames + 1;
            return publish;
        }

        enum class MirrorOutcome : uint32_t {
            Unset = 0,
            MirrorUnavailable,
            WaitingForObs,
            NoViewData,
            NoProjectionLayer,
            SwapchainNotTracked,
            TextureNotReady,
            DrawFailed,
            Mirroring,
        };

        static const char* describeMirrorOutcome(MirrorOutcome outcome) {
            switch (outcome) {
            case MirrorOutcome::MirrorUnavailable: return "mirror unavailable";
            case MirrorOutcome::WaitingForObs: return "waiting for OBS source";
            case MirrorOutcome::NoViewData: return "waiting for view data";
            case MirrorOutcome::NoProjectionLayer: return "no projection layer";
            case MirrorOutcome::SwapchainNotTracked: return "swapchain not tracked";
            case MirrorOutcome::TextureNotReady: return "texture not ready";
            case MirrorOutcome::DrawFailed: return "draw failed";
            case MirrorOutcome::Mirroring: return "actively mirroring to OBS";
            default: return "session start";
            }
        }

        void noteMirrorOutcome(MirrorOutcome outcome) {
            if (outcome == _lastMirrorOutcome) {
                ++_mirrorOutcomeFrames;
                return;
            }
            if (_mirrorOutcomeTransitionLogs < 40) {
                ++_mirrorOutcomeTransitionLogs;
                Log("Mirror state: %s (after %u frames of: %s)\n",
                    describeMirrorOutcome(outcome),
                    _mirrorOutcomeFrames,
                    describeMirrorOutcome(_lastMirrorOutcome));
            }
            _lastMirrorOutcome = outcome;
            _mirrorOutcomeFrames = 0;
        }

        static void noteMirrorCopyResult(Swapchain& state, bool copied, const char* reason) {
            if (copied) {
                if (state._copySkipWarned)
                    Log("Mirror copy recovered after %u skipped frames\n", state._copySkipStreak);
                state._copySkipStreak = 0;
                state._copySkipWarned = false;
                return;
            }
            ++state._copySkipStreak;
            if (!state._copySkipWarned && state._copySkipStreak >= 90) {
                state._copySkipWarned = true;
                Log("Mirror copy skipped %u consecutive frames (%s)\n",
                    state._copySkipStreak,
                    reason ? reason : "unknown");
            }
        }

        void ensureMirror() {
            if (_mirror)
                return;

            ComPtr<IDXGIAdapter> adapter;
            if (_xrGraphicsAPI == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR && _d3d11Device) {
                ComPtr<IDXGIDevice> dxgiDevice;
                if (SUCCEEDED(_d3d11Device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))))
                    dxgiDevice->GetAdapter(adapter.ReleaseAndGetAddressOf());
            } else if (_xrGraphicsAPI == XR_TYPE_GRAPHICS_BINDING_D3D12_KHR && _d3d12Device) {
                const LUID luid = _d3d12Device->GetAdapterLuid();
                ComPtr<IDXGIFactory4> factory;
                if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
                    factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf()));
            }

            _mirror = std::make_unique<D3D11Mirror>(adapter.Get());
            if (!_mirror->initialized()) {
                Log("Mirror initialization failed; OBS mirroring disabled\n");
            } else {
                _mirror->setApplicationInfo(GetApplicationName().c_str());
            }
        }

        bool isSessionHandled(XrSession session) const {
            return _sessions.find(session) != _sessions.cend();
        }

        bool isSwapchainHandled(XrSwapchain swapchain) const {
            return _swapchains.find(swapchain) != _swapchains.cend();
        }

        std::unique_ptr<D3D11Mirror> _mirror;
        UINT64 _currentFenceValue{0};
        XrStructureType _xrGraphicsAPI = XR_TYPE_UNKNOWN;

        ID3D11Device* _d3d11Device = nullptr;
        ComPtr<ID3D11DeviceContext> _d3d11Context = nullptr;
        ID3D12Device* _d3d12Device = nullptr;
        ID3D12CommandQueue* _d3d12CommandQueue = nullptr;

        std::vector<XrViewConfigurationView> _xrViewsList{};
        std::vector<XrCompositionLayerProjectionView> _projectionViews{};
        XrExtent2Di _lastMirroredExtent{0, 0};

        std::map<XrSession, Session> _sessions;
        std::map<XrSwapchain, Swapchain> _swapchains;

        MirrorOutcome _lastMirrorOutcome = MirrorOutcome::Unset;
        uint32_t _mirrorOutcomeFrames = 0;
        uint32_t _mirrorOutcomeTransitionLogs = 0;
        bool _untrackedViewSpaceLogged = false;
        AlternateEyeState _aer;
    };

} // namespace

namespace layer_OpenXRMirrorLite {

    extern std::unique_ptr<OpenXrApi> g_instance;

    OpenXrApi* GetInstance() {
        if (!g_instance)
            g_instance = std::make_unique<OpenXrLayer>();
        return g_instance.get();
    }

} // namespace layer_OpenXRMirrorLite

BOOL APIENTRY DllMain(HMODULE /*hModule*/, DWORD ul_reason_for_call, LPVOID /*lpReserved*/) {
    switch (ul_reason_for_call) {
    case DLL_PROCESS_ATTACH:
        TraceLoggingRegister(layer_OpenXRMirrorLite::log::g_traceProvider);
        break;
    case DLL_PROCESS_DETACH:
        TraceLoggingUnregister(layer_OpenXRMirrorLite::log::g_traceProvider);
        break;
    default:
        break;
    }
    return TRUE;
}
