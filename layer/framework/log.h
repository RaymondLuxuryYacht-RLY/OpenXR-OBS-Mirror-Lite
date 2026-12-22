// MIT License
// Copyright (c) 2022-2023 Matthieu Bucchianeri

#pragma once

#include "pch.h"

namespace LAYER_NAMESPACE::log {

    TRACELOGGING_DECLARE_PROVIDER(g_traceProvider);

    extern TraceLoggingActivity<g_traceProvider> g_traceActivity;

#define IsTraceEnabled() TraceLoggingProviderEnabled(g_traceProvider, 0, 0)
#define TraceLocalActivity(activity) TraceLoggingActivity<g_traceProvider> activity;
#define TLArg(var, ...) TraceLoggingValue(var, ##__VA_ARGS__)
#define TLPArg(var, ...) TraceLoggingPointer(var, ##__VA_ARGS__)
#ifdef _M_IX86
#define TLXArg TLArg
#else
#define TLXArg TLPArg
#endif

    void Log(const char* fmt, ...);
    void DebugLog(const char* fmt, ...);
    void ErrorLog(const char* fmt, ...);

} // namespace LAYER_NAMESPACE::log
