// MIT License
// Copyright (c) 2022 Matthieu Bucchianeri

#pragma once

#include "framework/dispatch_table.h"

namespace layer_OpenXRMirrorLite {

    const std::string LayerName = "XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite";
    const std::string VersionString = "v0.1.0";

    OpenXrApi* GetInstance();
    void ResetInstance();

} // namespace layer_OpenXRMirrorLite
