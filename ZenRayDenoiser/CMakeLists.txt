cmake_minimum_required(VERSION 3.24)
project(ZenRayDenoiser VERSION 0.2.0 LANGUAGES CXX)

# Keep the SDK and its generated shaders outside the engine source tree.
set(NRD_STATIC_LIBRARY ON)
set(NRD_EMBEDS_DXIL_SHADERS OFF)
set(NRD_EMBEDS_DXBC_SHADERS OFF)
set(NRD_EMBEDS_SPIRV_SHADERS ON)
set(NRD_SUPPORTS_QUAD_INTRINSICS OFF)
set(NRD_SHADERS_PATH "${CMAKE_CURRENT_BINARY_DIR}/Shaders" CACHE STRING "NRD shader headers")
set(SHADERMAKE_FIND_DXC OFF CACHE BOOL "")
set(SHADERMAKE_FIND_FXC OFF CACHE BOOL "")
set(SHADERMAKE_BIN_OUTPUT_PATH "${CMAKE_CURRENT_BINARY_DIR}/Tools" CACHE STRING "")
if(MSVC AND NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()
add_subdirectory("${ZEN_NRD_SOURCE_DIR}" NRD EXCLUDE_FROM_ALL)

add_library(ZenRayDenoiser STATIC Source/NRDDenoiser.cpp)
target_include_directories(ZenRayDenoiser PUBLIC Include)
target_link_libraries(ZenRayDenoiser PUBLIC ZenRender::Runtime PRIVATE NRD spirv-reflect)
target_compile_features(ZenRayDenoiser PUBLIC cxx_std_20)
find_program(ZEN_NRD_DXC dxc HINTS "$ENV{VULKAN_SDK}/Bin" REQUIRED)
target_include_directories(ZenRayDenoiser PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set(guide_dir "${ZEN_RENDER_SOURCE_DIR}/Shaders/Common")
set(shared_dir "${ZEN_RENDER_SOURCE_DIR}/Include/ZenRender/Features/Shared")
foreach(variant IN ITEMS Diffuse Combined Separate)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/Prepare${variant}.h")
    set(defines)
    if(NOT variant STREQUAL Diffuse)
        list(APPEND defines -DSPECULAR)
    endif()
    if(variant STREQUAL Separate)
        list(APPEND defines -DSEPARATE_SPECULAR_GUIDE)
    endif()
    add_custom_command(OUTPUT "${header}"
        COMMAND "${ZEN_NRD_DXC}" -spirv -fspv-target-env=vulkan1.2 -T cs_6_0 -E main
            -I "${ZEN_NRD_SOURCE_DIR}/Shaders" -I "${guide_dir}" -I "${shared_dir}" ${defines} -Vn "kPrepare${variant}" -Fh "${header}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/Prepare.hlsl"
        DEPENDS Shaders/Prepare.hlsl "${guide_dir}/gbuffer_coat.glsl" "${shared_dir}/PerPixelGI.h" "${ZEN_NRD_SOURCE_DIR}/Shaders/NRD.hlsli"
            "${ZEN_NRD_SOURCE_DIR}/Shaders/NRDConfig.hlsli" VERBATIM)
    target_sources(ZenRayDenoiser PRIVATE "${header}")
endforeach()
