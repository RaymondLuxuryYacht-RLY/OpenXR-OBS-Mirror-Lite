// MIT License
// Copyright (c) 2022 Matthieu Bucchianeri

#pragma once

#ifndef LAYER_NAMESPACE
#error Must define LAYER_NAMESPACE
#endif

namespace LAYER_NAMESPACE {

    XrResult XRAPI_CALL xrGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function);
    XrResult XRAPI_CALL xrCreateApiLayerInstance(const XrInstanceCreateInfo* instanceCreateInfo,
                                                 const struct XrApiLayerCreateInfo* apiLayerInfo,
                                                 XrInstance* instance);

} // namespace LAYER_NAMESPACE
