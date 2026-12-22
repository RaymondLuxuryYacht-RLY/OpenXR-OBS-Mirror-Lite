cmake_minimum_required(VERSION 3.24)
project(OpenXR-OBS-Mirror-Lite LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT OPENXR_INCLUDE_DIR)
    message(FATAL_ERROR "OPENXR_INCLUDE_DIR must be set (run scripts/Build.ps1).")
endif()
if(NOT OBS_SOURCE_DIR OR NOT OBS_IMPORT_LIBRARY)
    message(FATAL_ERROR "OBS_SOURCE_DIR and OBS_IMPORT_LIBRARY must be set (run scripts/Build.ps1).")
endif()

# ---------------------------------------------------------------------------
# 1. OpenXR API Layer (XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite.dll)
# ---------------------------------------------------------------------------
add_library(XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite SHARED
    layer/pch.cpp
    layer/layer.cpp
    layer/dx11mirror.cpp
    layer/framework/dispatch.cpp
    layer/framework/dispatch_table.cpp
    layer/framework/entry.cpp
    layer/framework/log.cpp
)

target_precompile_headers(XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite PRIVATE
    layer/pch.h
)

target_compile_definitions(XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite PRIVATE
    LAYER_NAMESPACE=layer_OpenXRMirrorLite
    _CRT_SECURE_NO_WARNINGS
    UNICODE
    _UNICODE
)

target_include_directories(XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite PRIVATE
    ${CMAKE_SOURCE_DIR}/shared
    ${CMAKE_SOURCE_DIR}/layer
    ${CMAKE_SOURCE_DIR}/layer/framework
    ${OPENXR_INCLUDE_DIR}
)

target_link_libraries(XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite PRIVATE
    d3d11
    d3d12
    dxgi
    d3dcompiler
    advapi32
)

# ---------------------------------------------------------------------------
# 2. OBS Studio Input Plugin (win-openxr-mirror-lite.dll)
# ---------------------------------------------------------------------------
set(OBS_RELEASE_CANDIDATE 0)
set(OBS_BETA 0)
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/config")
configure_file("${OBS_SOURCE_DIR}/libobs/obsconfig.h.in"
    "${CMAKE_BINARY_DIR}/config/obsconfig.h" @ONLY)

add_library(libobs SHARED IMPORTED)
set_target_properties(libobs PROPERTIES
    IMPORTED_IMPLIB "${OBS_IMPORT_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${OBS_SOURCE_DIR}/libobs;${CMAKE_BINARY_DIR}/config"
)

add_library(win-openxr-mirror-lite MODULE
    obs-plugin/win-openxr-mirror-lite.cpp
)

target_include_directories(win-openxr-mirror-lite PRIVATE
    ${CMAKE_SOURCE_DIR}/shared
)

target_link_libraries(win-openxr-mirror-lite PRIVATE
    libobs
    d3d11
    dxgi
)

if(MSVC)
    foreach(tgt XR_APILAYER_NOVENDOR_OpenXRObsMirrorLite win-openxr-mirror-lite)
        # /Brepro + /PDBALTPATH:%_PDB% keep builds deterministic and strip local
        # filesystem paths from the PE debug directory.
        target_compile_options(${tgt} PRIVATE /W3 /Brepro)
        target_link_options(${tgt} PRIVATE /Brepro "/PDBALTPATH:%_PDB%")
    endforeach()
endif()
