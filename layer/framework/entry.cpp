// MIT License
// Copyright (c) 2021-2022 Matthieu Bucchianeri

#include "pch.h"

#include "layer.h"
#include "dispatch.h"
#include "log.h"

#ifndef LAYER_NAMESPACE
#error Must define LAYER_NAMESPACE
#endif

namespace LAYER_NAMESPACE {
    std::filesystem::path dllHome;
    std::filesystem::path dllFullPath;

    namespace log {
        std::ofstream logStream;
    } // namespace log
} // namespace LAYER_NAMESPACE

using namespace LAYER_NAMESPACE;
using namespace LAYER_NAMESPACE::log;

extern "C" {

XrResult __declspec(dllexport) XRAPI_CALL
    xrNegotiateLoaderApiLayerInterface(const XrNegotiateLoaderInfo* const loaderInfo,
                                       const char* const apiLayerName,
                                       XrNegotiateApiLayerRequest* const apiLayerRequest) {
    TraceLoggingWrite(g_traceProvider, "xrNegotiateLoaderApiLayerInterface");

    if (dllHome.empty()) {
        HMODULE module = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(&dllHome),
                               &module)) {
            char path[_MAX_PATH] = {};
            GetModuleFileNameA(module, path, sizeof(path));
            dllFullPath = std::filesystem::path(path);
            dllHome = dllFullPath.parent_path();
        }
    }

    if (!logStream.is_open()) {
        const char* localAppDataEnv = getenv("LOCALAPPDATA");
        if (localAppDataEnv && localAppDataEnv[0] != '\0') {
            const std::filesystem::path logFile = std::filesystem::path(localAppDataEnv) / (LayerName + ".log");
            constexpr std::uintmax_t kMaxLogBytes = 5 * 1024 * 1024;
            std::error_code ec;
            if (std::filesystem::exists(logFile, ec) && std::filesystem::file_size(logFile, ec) > kMaxLogBytes) {
                std::filesystem::path rotated = logFile;
                rotated += ".old";
                std::filesystem::remove(rotated, ec);
                std::filesystem::rename(logFile, rotated, ec);
            }
            logStream.open(logFile.string(), std::ios_base::app);
            Log("\n-------- New session (pid %u) --------\n", GetCurrentProcessId());
        }
    }

    DebugLog("--> xrNegotiateLoaderApiLayerInterface\n");

    if (apiLayerName && apiLayerName != LayerName) {
        ErrorLog("Invalid apiLayerName \"%s\"\n", apiLayerName);
        return XR_ERROR_INITIALIZATION_FAILED;
    }

    if (!loaderInfo || !apiLayerRequest || loaderInfo->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
        loaderInfo->structVersion != XR_LOADER_INFO_STRUCT_VERSION ||
        loaderInfo->structSize != sizeof(XrNegotiateLoaderInfo) ||
        apiLayerRequest->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST ||
        apiLayerRequest->structVersion != XR_API_LAYER_INFO_STRUCT_VERSION ||
        apiLayerRequest->structSize != sizeof(XrNegotiateApiLayerRequest) ||
        loaderInfo->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION ||
        loaderInfo->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION ||
        loaderInfo->maxApiVersion < XR_API_VERSION_1_0 || loaderInfo->minApiVersion > XR_CURRENT_API_VERSION) {
        ErrorLog("xrNegotiateLoaderApiLayerInterface validation failed\n");
        return XR_ERROR_INITIALIZATION_FAILED;
    }

    apiLayerRequest->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
    apiLayerRequest->layerApiVersion = XR_API_VERSION_1_0;
    apiLayerRequest->getInstanceProcAddr = reinterpret_cast<PFN_xrGetInstanceProcAddr>(xrGetInstanceProcAddr);
    apiLayerRequest->createApiLayerInstance = reinterpret_cast<PFN_xrCreateApiLayerInstance>(xrCreateApiLayerInstance);

    DebugLog("<-- xrNegotiateLoaderApiLayerInterface\n");

    Log("%s layer (%s) is active\n", LayerName.c_str(), VersionString.c_str());
    if (!dllFullPath.empty()) {
        Log("Layer DLL: %s\n", dllFullPath.string().c_str());
    }

    TraceLoggingWrite(g_traceProvider, "xrNegotiateLoaderApiLayerInterface_Complete");
    return XR_SUCCESS;
}

} // extern "C"
