// MIT License
// Copyright (c) 2022-2023 Matthieu Bucchianeri

#include "pch.h"
#include "log.h"

namespace {
    constexpr uint32_t k_maxLoggedErrors = 100;
    uint32_t g_globalErrorCount = 0;
} // namespace

namespace LAYER_NAMESPACE::log {
    extern std::ofstream logStream;

    // {9e7c5a31-4f8b-4d12-9a63-7c2f81b4e509}
    TRACELOGGING_DEFINE_PROVIDER(g_traceProvider,
                                 "OpenXRObsMirrorLite",
                                 (0x4b2e8a19, 0x6c3d, 0x4f71, 0x8a, 0x52, 0x91, 0x3e, 0x74, 0xc6, 0xd8, 0x15));

    TraceLoggingActivity<g_traceProvider> g_traceActivity;

    namespace {
        void InternalLog(const char* fmt, va_list va) {
            const std::time_t now = std::time(nullptr);
            std::tm localTm{};
            localtime_s(&localTm, &now);

            char buf[1024];
            size_t offset = std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S %z: ", &localTm);
            vsnprintf_s(buf + offset, sizeof(buf) - offset, _TRUNCATE, fmt, va);
            OutputDebugStringA(buf);
            if (logStream.is_open()) {
                logStream << buf;
                logStream.flush();
            }
        }
    } // namespace

    void Log(const char* fmt, ...) {
        va_list va;
        va_start(va, fmt);
        InternalLog(fmt, va);
        va_end(va);
    }

    void ErrorLog(const char* fmt, ...) {
        if (g_globalErrorCount++ < k_maxLoggedErrors) {
            va_list va;
            va_start(va, fmt);
            InternalLog(fmt, va);
            va_end(va);
            if (g_globalErrorCount == k_maxLoggedErrors) {
                Log("Maximum number of errors logged. Going silent.\n");
            }
        }
    }

    void DebugLog(const char* fmt, ...) {
#ifdef _DEBUG
        va_list va;
        va_start(va, fmt);
        InternalLog(fmt, va);
        va_end(va);
#else
        (void)fmt;
#endif
    }

} // namespace LAYER_NAMESPACE::log
