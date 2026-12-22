// MIT License
// Copyright (c) 2022 Matthieu Bucchianeri

#include "pch.h"
#include "layer.h"
#include "log.h"
#include "util.h"

namespace LAYER_NAMESPACE {

    std::unique_ptr<OpenXrApi> g_instance;

    void ResetInstance() {
        g_instance.reset();
    }

    namespace {

        XrResult XRAPI_CALL trampoline_xrDestroyInstance(XrInstance instance) {
            XrResult res = XR_ERROR_HANDLE_INVALID;
            if (g_instance) {
                res = g_instance->xrDestroyInstance(instance);
                ResetInstance();
            }
            return res;
        }

        XrResult XRAPI_CALL trampoline_xrCreateSession(XrInstance instance,
                                                       const XrSessionCreateInfo* createInfo,
                                                       XrSession* session) {
            return GetInstance()->xrCreateSession(instance, createInfo, session);
        }

        XrResult XRAPI_CALL trampoline_xrDestroySession(XrSession session) {
            return GetInstance()->xrDestroySession(session);
        }

        XrResult XRAPI_CALL trampoline_xrCreateSwapchain(XrSession session,
                                                         const XrSwapchainCreateInfo* createInfo,
                                                         XrSwapchain* swapchain) {
            return GetInstance()->xrCreateSwapchain(session, createInfo, swapchain);
        }

        XrResult XRAPI_CALL trampoline_xrDestroySwapchain(XrSwapchain swapchain) {
            return GetInstance()->xrDestroySwapchain(swapchain);
        }

        XrResult XRAPI_CALL trampoline_xrEnumerateSwapchainImages(XrSwapchain swapchain,
                                                                  uint32_t imageCapacityInput,
                                                                  uint32_t* imageCountOutput,
                                                                  XrSwapchainImageBaseHeader* images) {
            return GetInstance()->xrEnumerateSwapchainImages(swapchain, imageCapacityInput, imageCountOutput, images);
        }

        XrResult XRAPI_CALL trampoline_xrAcquireSwapchainImage(XrSwapchain swapchain,
                                                               const XrSwapchainImageAcquireInfo* acquireInfo,
                                                               uint32_t* index) {
            return GetInstance()->xrAcquireSwapchainImage(swapchain, acquireInfo, index);
        }

        XrResult XRAPI_CALL trampoline_xrReleaseSwapchainImage(XrSwapchain swapchain,
                                                               const XrSwapchainImageReleaseInfo* releaseInfo) {
            return GetInstance()->xrReleaseSwapchainImage(swapchain, releaseInfo);
        }

        XrResult XRAPI_CALL
        trampoline_xrEnumerateViewConfigurationViews(XrInstance instance,
                                                     XrSystemId systemId,
                                                     XrViewConfigurationType viewConfigurationType,
                                                     uint32_t viewCapacityInput,
                                                     uint32_t* viewCountOutput,
                                                     XrViewConfigurationView* views) {
            return GetInstance()->xrEnumerateViewConfigurationViews(
                instance, systemId, viewConfigurationType, viewCapacityInput, viewCountOutput, views);
        }

        XrResult XRAPI_CALL trampoline_xrLocateViews(XrSession session,
                                                     const XrViewLocateInfo* viewLocateInfo,
                                                     XrViewState* viewState,
                                                     uint32_t viewCapacityInput,
                                                     uint32_t* viewCountOutput,
                                                     XrView* views) {
            return GetInstance()->xrLocateViews(
                session, viewLocateInfo, viewState, viewCapacityInput, viewCountOutput, views);
        }

        XrResult XRAPI_CALL trampoline_xrBeginFrame(XrSession session, const XrFrameBeginInfo* frameBeginInfo) {
            return GetInstance()->xrBeginFrame(session, frameBeginInfo);
        }

        XrResult XRAPI_CALL trampoline_xrEndFrame(XrSession session, const XrFrameEndInfo* frameEndInfo) {
            return GetInstance()->xrEndFrame(session, frameEndInfo);
        }

        XrResult XRAPI_CALL trampoline_xrCreateReferenceSpace(XrSession session,
                                                              const XrReferenceSpaceCreateInfo* createInfo,
                                                              XrSpace* space) {
            return GetInstance()->xrCreateReferenceSpace(session, createInfo, space);
        }

        XrResult XRAPI_CALL trampoline_xrDestroySpace(XrSpace space) {
            return GetInstance()->xrDestroySpace(space);
        }

        template <typename Fn>
        void resolveProc(PFN_xrGetInstanceProcAddr gipa, XrInstance instance, const char* name, Fn& out) {
            PFN_xrVoidFunction fn = nullptr;
            if (XR_SUCCEEDED(gipa(instance, name, &fn))) {
                out = reinterpret_cast<Fn>(fn);
            }
        }

    } // namespace

    void OpenXrApi::SetGetInstanceProcAddr(PFN_xrGetInstanceProcAddr pfnGetInstanceProcAddr, XrInstance instance) {
        m_xrGetInstanceProcAddr = pfnGetInstanceProcAddr;
        m_instance = instance;

        resolveProc(pfnGetInstanceProcAddr, instance, "xrDestroyInstance", m_xrDestroyInstance);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrGetInstanceProperties", m_xrGetInstanceProperties);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrGetSystem", m_xrGetSystem);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrGetSystemProperties", m_xrGetSystemProperties);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrCreateSession", m_xrCreateSession);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrDestroySession", m_xrDestroySession);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrCreateSwapchain", m_xrCreateSwapchain);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrDestroySwapchain", m_xrDestroySwapchain);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrEnumerateSwapchainImages", m_xrEnumerateSwapchainImages);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrAcquireSwapchainImage", m_xrAcquireSwapchainImage);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrReleaseSwapchainImage", m_xrReleaseSwapchainImage);
        resolveProc(
            pfnGetInstanceProcAddr, instance, "xrEnumerateViewConfigurationViews", m_xrEnumerateViewConfigurationViews);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrLocateViews", m_xrLocateViews);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrBeginFrame", m_xrBeginFrame);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrEndFrame", m_xrEndFrame);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrCreateReferenceSpace", m_xrCreateReferenceSpace);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrDestroySpace", m_xrDestroySpace);
        resolveProc(pfnGetInstanceProcAddr, instance, "xrLocateSpace", m_xrLocateSpace);
    }

    XrResult OpenXrApi::xrGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function) {
        if (!m_xrGetInstanceProcAddr) {
            return XR_ERROR_HANDLE_INVALID;
        }
        const XrResult result = m_xrGetInstanceProcAddr(instance, name, function);
        if (XR_FAILED(result) || !name || !function) {
            return result;
        }

        const std::string_view fn(name);
        if (fn == "xrDestroyInstance") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrDestroyInstance);
        } else if (fn == "xrCreateSession") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrCreateSession);
        } else if (fn == "xrDestroySession") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrDestroySession);
        } else if (fn == "xrCreateSwapchain") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrCreateSwapchain);
        } else if (fn == "xrDestroySwapchain") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrDestroySwapchain);
        } else if (fn == "xrEnumerateSwapchainImages") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrEnumerateSwapchainImages);
        } else if (fn == "xrAcquireSwapchainImage") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrAcquireSwapchainImage);
        } else if (fn == "xrReleaseSwapchainImage") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrReleaseSwapchainImage);
        } else if (fn == "xrEnumerateViewConfigurationViews") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrEnumerateViewConfigurationViews);
        } else if (fn == "xrLocateViews") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrLocateViews);
        } else if (fn == "xrBeginFrame") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrBeginFrame);
        } else if (fn == "xrEndFrame") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrEndFrame);
        } else if (fn == "xrCreateReferenceSpace") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrCreateReferenceSpace);
        } else if (fn == "xrDestroySpace") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(trampoline_xrDestroySpace);
        }

        return result;
    }

    XrResult OpenXrApi::xrCreateInstance(const XrInstanceCreateInfo* createInfo) {
        if (createInfo) {
            m_applicationName = createInfo->applicationInfo.applicationName;
        }
        return XR_SUCCESS;
    }

    XrResult OpenXrApi::xrDestroyInstance(XrInstance instance) {
        return m_xrDestroyInstance ? m_xrDestroyInstance(instance) : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrCreateSession(XrInstance instance,
                                        const XrSessionCreateInfo* createInfo,
                                        XrSession* session) {
        return m_xrCreateSession ? m_xrCreateSession(instance, createInfo, session) : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrDestroySession(XrSession session) {
        return m_xrDestroySession ? m_xrDestroySession(session) : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrCreateSwapchain(XrSession session,
                                          const XrSwapchainCreateInfo* createInfo,
                                          XrSwapchain* swapchain) {
        return m_xrCreateSwapchain ? m_xrCreateSwapchain(session, createInfo, swapchain)
                                   : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrDestroySwapchain(XrSwapchain swapchain) {
        return m_xrDestroySwapchain ? m_xrDestroySwapchain(swapchain) : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrEnumerateSwapchainImages(XrSwapchain swapchain,
                                                   uint32_t imageCapacityInput,
                                                   uint32_t* imageCountOutput,
                                                   XrSwapchainImageBaseHeader* images) {
        return m_xrEnumerateSwapchainImages
                   ? m_xrEnumerateSwapchainImages(swapchain, imageCapacityInput, imageCountOutput, images)
                   : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrAcquireSwapchainImage(XrSwapchain swapchain,
                                                const XrSwapchainImageAcquireInfo* acquireInfo,
                                                uint32_t* index) {
        return m_xrAcquireSwapchainImage ? m_xrAcquireSwapchainImage(swapchain, acquireInfo, index)
                                         : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrReleaseSwapchainImage(XrSwapchain swapchain,
                                                const XrSwapchainImageReleaseInfo* releaseInfo) {
        return m_xrReleaseSwapchainImage ? m_xrReleaseSwapchainImage(swapchain, releaseInfo)
                                         : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrEnumerateViewConfigurationViews(XrInstance instance,
                                                          XrSystemId systemId,
                                                          XrViewConfigurationType viewConfigurationType,
                                                          uint32_t viewCapacityInput,
                                                          uint32_t* viewCountOutput,
                                                          XrViewConfigurationView* views) {
        return m_xrEnumerateViewConfigurationViews
                   ? m_xrEnumerateViewConfigurationViews(
                         instance, systemId, viewConfigurationType, viewCapacityInput, viewCountOutput, views)
                   : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrLocateViews(XrSession session,
                                      const XrViewLocateInfo* viewLocateInfo,
                                      XrViewState* viewState,
                                      uint32_t viewCapacityInput,
                                      uint32_t* viewCountOutput,
                                      XrView* views) {
        return m_xrLocateViews
                   ? m_xrLocateViews(session, viewLocateInfo, viewState, viewCapacityInput, viewCountOutput, views)
                   : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrBeginFrame(XrSession session, const XrFrameBeginInfo* frameBeginInfo) {
        return m_xrBeginFrame ? m_xrBeginFrame(session, frameBeginInfo) : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrEndFrame(XrSession session, const XrFrameEndInfo* frameEndInfo) {
        return m_xrEndFrame ? m_xrEndFrame(session, frameEndInfo) : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrCreateReferenceSpace(XrSession session,
                                               const XrReferenceSpaceCreateInfo* createInfo,
                                               XrSpace* space) {
        return m_xrCreateReferenceSpace ? m_xrCreateReferenceSpace(session, createInfo, space)
                                        : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrDestroySpace(XrSpace space) {
        return m_xrDestroySpace ? m_xrDestroySpace(space) : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrGetInstanceProperties(XrInstance instance, XrInstanceProperties* instanceProperties) {
        return m_xrGetInstanceProperties ? m_xrGetInstanceProperties(instance, instanceProperties)
                                         : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrGetSystem(XrInstance instance, const XrSystemGetInfo* getInfo, XrSystemId* systemId) {
        return m_xrGetSystem ? m_xrGetSystem(instance, getInfo, systemId) : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrGetSystemProperties(XrInstance instance,
                                              XrSystemId systemId,
                                              XrSystemProperties* properties) {
        return m_xrGetSystemProperties ? m_xrGetSystemProperties(instance, systemId, properties)
                                       : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    XrResult OpenXrApi::xrLocateSpace(XrSpace space, XrSpace baseSpace, XrTime time, XrSpaceLocation* location) {
        return m_xrLocateSpace ? m_xrLocateSpace(space, baseSpace, time, location) : XR_ERROR_FUNCTION_UNSUPPORTED;
    }

} // namespace LAYER_NAMESPACE
