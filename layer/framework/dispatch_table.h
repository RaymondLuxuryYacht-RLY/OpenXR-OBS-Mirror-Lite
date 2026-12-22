// MIT License
// Copyright (c) 2022 Matthieu Bucchianeri

#pragma once

#include "pch.h"

namespace LAYER_NAMESPACE {

    class OpenXrApi {
      public:
        virtual ~OpenXrApi() = default;

        void SetGetInstanceProcAddr(PFN_xrGetInstanceProcAddr pfnGetInstanceProcAddr, XrInstance instance);

        XrInstance GetXrInstance() const {
            return m_instance;
        }

        const std::string& GetApplicationName() const {
            return m_applicationName;
        }

        XrResult xrGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function);

        virtual XrResult xrCreateInstance(const XrInstanceCreateInfo* createInfo);
        virtual XrResult xrDestroyInstance(XrInstance instance);

        // Overridable OpenXR entry points
        virtual XrResult xrCreateSession(XrInstance instance,
                                         const XrSessionCreateInfo* createInfo,
                                         XrSession* session);
        virtual XrResult xrDestroySession(XrSession session);
        virtual XrResult xrCreateSwapchain(XrSession session,
                                           const XrSwapchainCreateInfo* createInfo,
                                           XrSwapchain* swapchain);
        virtual XrResult xrDestroySwapchain(XrSwapchain swapchain);
        virtual XrResult xrEnumerateSwapchainImages(XrSwapchain swapchain,
                                                    uint32_t imageCapacityInput,
                                                    uint32_t* imageCountOutput,
                                                    XrSwapchainImageBaseHeader* images);
        virtual XrResult xrAcquireSwapchainImage(XrSwapchain swapchain,
                                                 const XrSwapchainImageAcquireInfo* acquireInfo,
                                                 uint32_t* index);
        virtual XrResult xrReleaseSwapchainImage(XrSwapchain swapchain,
                                                 const XrSwapchainImageReleaseInfo* releaseInfo);
        virtual XrResult xrEnumerateViewConfigurationViews(XrInstance instance,
                                                           XrSystemId systemId,
                                                           XrViewConfigurationType viewConfigurationType,
                                                           uint32_t viewCapacityInput,
                                                           uint32_t* viewCountOutput,
                                                           XrViewConfigurationView* views);
        virtual XrResult xrLocateViews(XrSession session,
                                       const XrViewLocateInfo* viewLocateInfo,
                                       XrViewState* viewState,
                                       uint32_t viewCapacityInput,
                                       uint32_t* viewCountOutput,
                                       XrView* views);
        virtual XrResult xrBeginFrame(XrSession session, const XrFrameBeginInfo* frameBeginInfo);
        virtual XrResult xrEndFrame(XrSession session, const XrFrameEndInfo* frameEndInfo);
        virtual XrResult xrCreateReferenceSpace(XrSession session,
                                                const XrReferenceSpaceCreateInfo* createInfo,
                                                XrSpace* space);
        virtual XrResult xrDestroySpace(XrSpace space);

        // Runtime helper calls
        XrResult xrGetInstanceProperties(XrInstance instance, XrInstanceProperties* instanceProperties);
        XrResult xrGetSystem(XrInstance instance, const XrSystemGetInfo* getInfo, XrSystemId* systemId);
        XrResult xrGetSystemProperties(XrInstance instance,
                                       XrSystemId systemId,
                                       XrSystemProperties* properties);
        XrResult xrLocateSpace(XrSpace space, XrSpace baseSpace, XrTime time, XrSpaceLocation* location);

      protected:
        PFN_xrGetInstanceProcAddr m_xrGetInstanceProcAddr{nullptr};
        XrInstance m_instance{XR_NULL_HANDLE};
        std::string m_applicationName;

        // Next-layer / runtime function pointers
        PFN_xrDestroyInstance m_xrDestroyInstance{nullptr};
        PFN_xrGetInstanceProperties m_xrGetInstanceProperties{nullptr};
        PFN_xrGetSystem m_xrGetSystem{nullptr};
        PFN_xrGetSystemProperties m_xrGetSystemProperties{nullptr};
        PFN_xrCreateSession m_xrCreateSession{nullptr};
        PFN_xrDestroySession m_xrDestroySession{nullptr};
        PFN_xrCreateSwapchain m_xrCreateSwapchain{nullptr};
        PFN_xrDestroySwapchain m_xrDestroySwapchain{nullptr};
        PFN_xrEnumerateSwapchainImages m_xrEnumerateSwapchainImages{nullptr};
        PFN_xrAcquireSwapchainImage m_xrAcquireSwapchainImage{nullptr};
        PFN_xrReleaseSwapchainImage m_xrReleaseSwapchainImage{nullptr};
        PFN_xrEnumerateViewConfigurationViews m_xrEnumerateViewConfigurationViews{nullptr};
        PFN_xrLocateViews m_xrLocateViews{nullptr};
        PFN_xrBeginFrame m_xrBeginFrame{nullptr};
        PFN_xrEndFrame m_xrEndFrame{nullptr};
        PFN_xrCreateReferenceSpace m_xrCreateReferenceSpace{nullptr};
        PFN_xrDestroySpace m_xrDestroySpace{nullptr};
        PFN_xrLocateSpace m_xrLocateSpace{nullptr};
    };

} // namespace LAYER_NAMESPACE
