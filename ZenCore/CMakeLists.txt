set(ZEN_CORE_HEADERS
    Include/Graphics/RenderCore/V2/Renderer/DebugVisualization.h
    Include/Graphics/RenderCore/V2/RenderingSettings.h

    Include/AssetLib/TextureLoader.h
    Include/AssetLib/SceneAssetIO.h
    Source/AssetLib/AssetHash.h
    Include/AssetLib/SceneAsset.h
    Include/AssetLib/SurfaceGeometry.h
    Include/AssetLib/SceneRuntimeBuilder.h
    Include/AssetLib/ProcessedSceneAdapter.h
    Include/AssetLib/SceneLoader.h
    Include/AssetLib/SceneImporter.h
    Include/AssetLib/AssetId.h
    Include/AssetLib/MaterialAsset.h
    Include/AssetLib/AnimationTarget.h
    Include/AssetLib/AnimatedMaterial.h
    Include/AssetLib/SceneData.h
    Include/AssetLib/ImageAsset.h
    Include/Math/AABB.h
    Include/Math/Finite.h
    Include/AssetLib/SceneModelCatalog.h
    Include/AssetLib/Types.h


    Include/Utils/Errors.h

    Include/Math/Math.h



    Include/Graphics/Types/Frustum.h


    Include/Graphics/RenderCore/V2/Renderer/RendererServer.h
    Include/Graphics/RenderCore/V2/Renderer/RenderOverlay.h
    Include/Graphics/RenderCore/V2/Renderer/RendererUtils.h
    Include/Graphics/RenderCore/V2/Renderer/SkyboxRenderer.h
    Include/Graphics/RenderCore/V2/Renderer/DeferredLightingRenderer.h
    Include/Graphics/RenderCore/V2/Renderer/VoxelizerBase.h
    Include/Graphics/RenderCore/V2/Renderer/VoxelGIRenderer.h
    Include/Graphics/RenderCore/V2/Renderer/SceneShadowRenderer.h
    Include/Graphics/RenderCore/V2/Renderer/ComputeVoxelizer.h

    Include/Graphics/RenderCore/V2/RenderScene.h
    Include/Graphics/RenderCore/V2/FrameBufferRing.h
    Include/Graphics/RenderCore/V2/RenderObject.h
    Include/Graphics/RenderCore/V2/RenderDevice.h
    Include/Graphics/RenderCore/V2/RenderConfig.h
    Include/Graphics/RenderCore/V2/ComputeDispatch.h
    Include/Graphics/RenderCore/V2/VoxelResourcePlanning.h
    Include/Graphics/RenderCore/V2/RenderCoreDefs.h
    Include/Graphics/RenderCore/V2/TextureManager.h
    Include/Graphics/RenderCore/V2/ShaderProgram.h
    Include/Graphics/RenderCore/V2/RenderFrameState.h
    Include/Graphics/RenderCore/V2/StagingUploadQueue.h


    Include/SceneGraph/AABB.h
    Include/SceneGraph/Node.h
    Include/SceneGraph/Component.h
    Include/SceneGraph/Light.h
    Include/SceneGraph/Material.h
    Include/SceneGraph/Mesh.h
    Include/SceneGraph/Sampler.h
    Include/SceneGraph/Scene.h
    Include/SceneGraph/SceneAsset.h
    Include/SceneGraph/SceneAnimation.h
    Include/SceneGraph/MaterialFeatures.h
    Include/SceneGraph/SubMesh.h
    Include/SceneGraph/Texture.h
    Include/SceneGraph/Transform.h
    Include/SceneGraph/Camera.h

    Include/Systems/SceneEditor.h




    Include/Platform/FileSystem.h
    Include/Platform/InputController.h
    Include/Platform/NativeWindow.h
    Include/Platform/Timer.h
    Include/Platform/ConfigLoader.h
)

set(ZEN_SCENE_FEATURE_SOURCES
    Source/Graphics/RenderCore/V2/Features/SceneInputs.h
    Source/Graphics/RenderCore/V2/Features/GBufferDrawGroups.h
    Source/Graphics/RenderCore/V2/Features/WorkspaceFeature.cpp
    Source/Graphics/RenderCore/V2/Features/WorkspaceFeature.h
    Source/Graphics/RenderCore/V2/Features/SkyboxFeature.cpp
    Source/Graphics/RenderCore/V2/Features/SkyboxFeature.h
    Source/Graphics/RenderCore/V2/Features/SceneCullingFeature.cpp
    Source/Graphics/RenderCore/V2/Features/SceneCullingFeature.h
    Source/Graphics/RenderCore/V2/Features/GBufferFeature.cpp
    Source/Graphics/RenderCore/V2/Features/GBufferFeature.h
    Source/Graphics/RenderCore/V2/Features/ShadowFeature.cpp
    Source/Graphics/RenderCore/V2/Features/ShadowFeature.h
    Source/Graphics/RenderCore/V2/Features/LightingFeature.cpp
    Source/Graphics/RenderCore/V2/Features/LightingFeature.h
    Source/Graphics/RenderCore/V2/Features/ForwardFeature.cpp
    Source/Graphics/RenderCore/V2/Features/ForwardFeature.h
    Source/Graphics/RenderCore/V2/Features/ToneMappingFeature.cpp
    Source/Graphics/RenderCore/V2/Features/ToneMappingFeature.h
    Source/Graphics/RenderCore/V2/Features/GI/GIFeatures.h
    Source/Graphics/RenderCore/V2/Features/GI/VoxelizerBase.cpp
    Source/Graphics/RenderCore/V2/Features/GI/VoxelGIRenderer.cpp
    Source/Graphics/RenderCore/V2/Features/GI/HybridGIRenderer.cpp
    Source/Graphics/RenderCore/V2/Features/GI/WorldRadianceCache.cpp
    Source/Graphics/RenderCore/V2/Features/GI/ScreenProbeGI.cpp
    Source/Graphics/RenderCore/V2/Features/GI/GlossyReflections.cpp
    Source/Graphics/RenderCore/V2/Features/GI/VisibilityFeature.cpp
    Source/Graphics/RenderCore/V2/Features/GI/VoxelizationFeature.cpp
    Source/Graphics/RenderCore/V2/Features/GI/VoxelRadianceFeature.cpp
    Source/Graphics/RenderCore/V2/Features/GI/WorldRadianceCacheFeature.cpp
    Source/Graphics/RenderCore/V2/Features/GI/ScreenProbeFeature.cpp
    Source/Graphics/RenderCore/V2/Features/GI/GlossyReflectionsFeature.cpp
    Source/Graphics/RenderCore/V2/Features/GI/ScreenProbeGatherFeature.cpp
    Source/Graphics/RenderCore/V2/Features/GI/PixelGatherFeature.cpp
)

set(ZEN_CORE_SOURCES
    Source/Graphics/RenderCore/V2/DebugVisualization.cpp
    Source/Graphics/RenderCore/V2/RenderingSettings.cpp
    Source/AssetLib/TextureLoader.cpp
    Source/AssetLib/ImageAsset.cpp
    Source/AssetLib/SurfaceGeometry.cpp
    Source/AssetLib/SceneRuntimeBuilder.cpp
    Source/AssetLib/ProcessedSceneAdapter.cpp
    Source/AssetLib/ProcessedSceneIO.cpp
    Source/AssetLib/ProcessedSceneIO.h
    Source/AssetLib/SceneAssetValidation.cpp
    Source/AssetLib/SceneAssetIO.cpp
    Source/AssetLib/SceneRuntimeBuilderInternal.h
    Source/AssetLib/AssetPaths.h
    Source/AssetLib/AssetHash.cpp
    Source/AssetLib/SceneLoader.cpp
    Source/AssetLib/SceneAssembly.cpp
    Source/AssetLib/SceneImporter.cpp
    Source/AssetLib/SceneModelCatalog.cpp

    Source/Graphics/RenderCore/V2/RendererServer.cpp
    Source/Graphics/RenderCore/V2/ScenePipeline.cpp
    Source/Graphics/RenderCore/V2/ScenePipeline.h
    ${ZEN_SCENE_FEATURE_SOURCES}
    Source/Graphics/RenderCore/V2/Features/DebugFeature.cpp
    Source/Graphics/RenderCore/V2/Features/DebugFeature.h
    Source/Graphics/RenderCore/V2/Features/PresentationFeature.cpp
    Source/Graphics/RenderCore/V2/Features/PresentationFeature.h
    Source/Graphics/RenderCore/V2/Features/GI/ComputeVoxelizer.cpp
    Source/Graphics/RenderCore/V2/SceneLighting.cpp
    Source/Graphics/RenderCore/V2/VoxelResourcePlanning.cpp
    Source/Graphics/RenderCore/V2/VoxelGISettings.cpp
    Source/Graphics/RenderCore/V2/RendererServerSettings.cpp
    Source/Graphics/RenderCore/V2/RenderScene.cpp
    Source/Graphics/RenderCore/V2/FrameBufferRing.cpp
    Source/Graphics/RenderCore/V2/RenderSceneResources.cpp
    Source/Graphics/RenderCore/V2/RenderSceneGeometry.cpp
    Source/Graphics/RenderCore/V2/RenderObject.cpp
    Source/Graphics/RenderCore/V2/RenderDevice.cpp
    Source/Graphics/RenderCore/V2/SpatialTextureSampling.cpp
    Source/Graphics/RenderCore/V2/StagingUploadQueue.cpp
    Source/Graphics/RenderCore/V2/DeferredLightingRenderer.cpp
    Source/Graphics/RenderCore/V2/ForwardDrawCache.cpp
    Source/Graphics/RenderCore/V2/ForwardDepthSort.cpp
    Source/Graphics/RenderCore/V2/ForwardGPUDraws.cpp
    Source/Graphics/RenderCore/V2/ForwardClusterCulling.cpp
    Source/Graphics/RenderCore/V2/TextureManager.cpp
    Source/Graphics/RenderCore/V2/SkyboxRenderer.cpp
    Source/Graphics/RenderCore/V2/SceneRayQuery.cpp
    Source/Graphics/RenderCore/V2/SceneOpacityMicromap.cpp
    Source/Graphics/RenderCore/V2/DistanceFieldScene.cpp
    Source/Graphics/RenderCore/V2/SceneShadowRenderer.cpp
    Source/Graphics/RenderCore/V2/ShaderProgram.cpp


    Source/SceneGraph/Scene.cpp
    Source/SceneGraph/SceneAnimation.cpp
    Source/SceneGraph/SceneAnimationTarget.cpp
    Source/SceneGraph/Transform.cpp
    Source/SceneGraph/Camera.cpp

    Source/Systems/SceneEditor.cpp





    Source/Platform/FileSystem.cpp
    Source/Platform/WindowSurface.cpp
    Source/Platform/NativeWindow.cpp
    Source/Platform/InputController.cpp

)


add_library(ZenCore)
if(WIN32)
    target_sources(ZenCore PRIVATE Source/Platform/Win32CommandLine.cpp)
endif()
target_sources(ZenCore PRIVATE Source/Runtime/NavigationCamera.cpp Source/Runtime/RuntimeLaunchSettings.cpp
    Source/Graphics/RenderCore/V2/ScenePresentation.cpp
    Source/Graphics/RenderCore/V2/SceneCapture.cpp
    Source/Graphics/RenderCore/V2/SceneRendering.cpp)

# Runtime setup loading is needed even when source import tools are disabled.
if(NOT TARGET simdjson)
    include(FetchContent)
    set(SIMDJSON_DEVELOPER_MODE OFF CACHE BOOL "Build simdjson developer tools")
    FetchContent_Declare(simdjson
        URL https://codeload.github.com/simdjson/simdjson/zip/refs/tags/v4.6.11
        URL_HASH SHA256=5a3bc470d53b0324dfcbef952fdbd004655d7a4f7a6558fb94122cb9f233f2d0)
    FetchContent_MakeAvailable(simdjson)
endif()
target_link_libraries(ZenCore PRIVATE simdjson)
target_sources(ZenCore PRIVATE ${ZEN_CORE_HEADERS} ${ZEN_CORE_SOURCES})

# RenderCoreTest compiles this subset against its fake backend. The list stays here so that an
# engine refactor can update it without a ZenTest change.
add_library(ZenRenderCoreTestSources INTERFACE)
target_link_libraries(ZenRenderCoreTestSources INTERFACE ZenRender::Renderer ZenRHI::Core ZenFoundation::Foundation ZenAsset::Reader zen_asset_kernels)
target_include_directories(ZenRenderCoreTestSources INTERFACE "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/Source")
target_sources(ZenRenderCoreTestSources INTERFACE
    ${ZEN_SCENE_FEATURE_SOURCES}
    Source/AssetLib/AssetHash.cpp
    Source/AssetLib/ImageAsset.cpp
    Source/AssetLib/SurfaceGeometry.cpp
    Source/Graphics/RenderCore/V2/DebugVisualization.cpp
    Source/Graphics/RenderCore/V2/RenderDevice.cpp
    Source/Graphics/RenderCore/V2/SpatialTextureSampling.cpp
    Source/Graphics/RenderCore/V2/RenderObject.cpp
    Source/Graphics/RenderCore/V2/FrameBufferRing.cpp
    Source/Graphics/RenderCore/V2/ShaderProgram.cpp
    Source/Graphics/RenderCore/V2/TextureManager.cpp
    Source/Graphics/RenderCore/V2/StagingUploadQueue.cpp
    Source/Graphics/RenderCore/V2/SceneLighting.cpp
    Source/Graphics/RenderCore/V2/RenderingSettings.cpp
    Source/Graphics/RenderCore/V2/VoxelResourcePlanning.cpp
    Source/Graphics/RenderCore/V2/VoxelGISettings.cpp
    Source/Graphics/RenderCore/V2/SceneRayQuery.cpp
    Source/Graphics/RenderCore/V2/SceneOpacityMicromap.cpp
    Source/Graphics/RenderCore/V2/DistanceFieldScene.cpp
    Source/Graphics/RenderCore/V2/SceneShadowRenderer.cpp
    Source/Graphics/RenderCore/V2/DeferredLightingRenderer.cpp
    Source/Graphics/RenderCore/V2/ForwardDrawCache.cpp
    Source/Graphics/RenderCore/V2/ForwardDepthSort.cpp
    Source/Graphics/RenderCore/V2/ForwardGPUDraws.cpp
    Source/Graphics/RenderCore/V2/ForwardClusterCulling.cpp
    Source/Graphics/RenderCore/V2/SkyboxRenderer.cpp
    Source/Graphics/RenderCore/V2/RenderSceneResources.cpp
)
target_link_libraries(ZenCore PUBLIC ZenRender::Renderer ZenRHI::ZenRHI ZenFoundation::Foundation)
target_include_directories(ZenCore PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/Include
    ${VULKAN_INCLUDE_DIR}
)

target_link_libraries(ZenCore PUBLIC
    ZenAsset::Format
    spdlog
    gli
    glm
    stb
)
target_link_libraries(ZenCore PRIVATE ZenAsset::Reader)

add_subdirectory(Source/AssetLib/Kernels)
target_link_libraries(ZenCore PRIVATE zen_asset_kernels)

############################################################
#                    Build Shaders                         #
############################################################
set(SHADER_SRC_PATH ${PROJECT_SOURCE_DIR}/Data/Shaders/)
set(SHADER_SPV_PATH ${PROJECT_SOURCE_DIR}/Data/SpvShaders/)
file(GLOB_RECURSE ZEN_SHADER_FILES CONFIGURE_DEPENDS
    "${SHADER_SRC_PATH}/*.frag"
    "${SHADER_SRC_PATH}/*.vert"
    "${SHADER_SRC_PATH}/*.geom"
    "${SHADER_SRC_PATH}/*.comp"
    "${SHADER_SRC_PATH}/*.rgen"
    "${SHADER_SRC_PATH}/*.rmiss"
    "${SHADER_SRC_PATH}/*.rchit"
    "${SHADER_SRC_PATH}/*.rahit"
    "${SHADER_SRC_PATH}/*.rcall"
)

message(STATUS "Spv Shader path: ${SHADER_SPV_PATH}")

set(ZEN_MICROMAP_SHADER_PATHS "")
set(ZEN_HIT_STREAM_SHADER_PATHS "")
set(ZEN_INVOCATION_REORDER_SHADER_PATHS "")
foreach (GLSL ${ZEN_SHADER_FILES})
    get_filename_component(FILE_NAME ${GLSL} NAME)
    get_filename_component(FILE_PATH ${GLSL} DIRECTORY)
    file(RELATIVE_PATH RELATIVE_FILE_PATH ${SHADER_SRC_PATH} ${FILE_PATH})
    file(READ "${GLSL}" SHADER_SOURCE)
    set(SHADER_VARIANTS base)
    if(FILE_NAME MATCHES "\\.(rgen|rchit)$" AND SHADER_SOURCE MATCHES "ray_pipeline.glsl")
        list(APPEND SHADER_VARIANTS ser_nv ser_ext)
        string(APPEND ZEN_INVOCATION_REORDER_SHADER_PATHS "    \"${RELATIVE_FILE_PATH}/${FILE_NAME}.spv\",\n")
    endif()
    if(SHADER_SOURCE MATCHES "include \"forward_material.glsl\"")
        list(APPEND SHADER_VARIANTS gpu)
    endif()
    if((SHADER_SOURCE MATCHES "GL_EXT_ray_query" AND NOT SHADER_SOURCE MATCHES "gl_EnableOpacityMicromapEXT")
        OR (FILE_NAME MATCHES "\\.rchit$" AND SHADER_SOURCE MATCHES "hybrid_hit.glsl"))
        foreach(BASE_VARIANT ${SHADER_VARIANTS})
            list(APPEND SHADER_VARIANTS ${BASE_VARIANT}_stream)
        endforeach()
    endif()
    if(FILE_NAME MATCHES "^hybrid_trace(_noguide)?_field(_young)?[.]comp$")
        list(APPEND SHADER_VARIANTS world32 world64)
    endif()
    if(FILE_NAME MATCHES "^gi_denoise_temporal(_validation)?(_antilag)?(_bicubic)?[.]comp$")
        list(APPEND SHADER_VARIANTS seed32 seed64)
    endif()
    foreach(VARIANT ${SHADER_VARIANTS})
        set(VARIANT_SUFFIX "")
        set(VARIANT_DEFINITIONS "")
        if(VARIANT MATCHES "^seed(32|64)$")
            set(VARIANT_SUFFIX ".${VARIANT}")
            list(APPEND VARIANT_DEFINITIONS -DDENOISE_WEIGHTED_SEED=1)
            if(VARIANT STREQUAL "seed64")
                list(APPEND VARIANT_DEFINITIONS -DGI_CACHE_KEY64=1)
            endif()
        endif()
        if(VARIANT MATCHES "^world(32|64)$")
            set(VARIANT_SUFFIX ".${VARIANT}")
            list(APPEND VARIANT_DEFINITIONS -DHYBRID_FIELD_WORLD_CACHE=1)
            if(VARIANT STREQUAL "world64")
                list(APPEND VARIANT_DEFINITIONS -DGI_CACHE_KEY64=1)
            endif()
        endif()
        if(VARIANT MATCHES "^ser_")
            string(REGEX REPLACE "_stream$" "" SER_VARIANT "${VARIANT}")
            string(APPEND VARIANT_SUFFIX ".${SER_VARIANT}")
            string(TOUPPER "${SER_VARIANT}" SER_DEFINE)
            string(REPLACE "SER_" "ZEN_INVOCATION_REORDER_" SER_DEFINE "${SER_DEFINE}")
            list(APPEND VARIANT_DEFINITIONS "-D${SER_DEFINE}=1")
        endif()
        if(VARIANT MATCHES "^gpu")
            string(APPEND VARIANT_SUFFIX ".gpu")
            list(APPEND VARIANT_DEFINITIONS -DGPU_FORWARD_DRAW=1)
        endif()
        if(VARIANT MATCHES "_stream$")
            string(APPEND ZEN_HIT_STREAM_SHADER_PATHS "    \"${RELATIVE_FILE_PATH}/${FILE_NAME}${VARIANT_SUFFIX}.spv\",\n")
            string(APPEND VARIANT_SUFFIX ".stream")
            list(APPEND VARIANT_DEFINITIONS -DHYBRID_HIT_STREAM=1)
        endif()
        set(SPIRV "${SHADER_SPV_PATH}/${RELATIVE_FILE_PATH}/${FILE_NAME}${VARIANT_SUFFIX}.spv")
        set(SPIRV_TARGET spirv1.3)
        if(FILE_NAME MATCHES "^ray_query_micromap_.*\\.comp$" OR FILE_NAME MATCHES "\\.(rgen|rmiss|rchit|rahit|rcall)$")
            set(SPIRV_TARGET spirv1.4)
        endif()
        add_custom_command(
            OUTPUT ${SPIRV}
            COMMAND ${GLSL_VALIDATOR} --target-env ${SPIRV_TARGET} -V ${VARIANT_DEFINITIONS} ${GLSL} -o ${SPIRV}
                    -I${PROJECT_SOURCE_DIR}/ZenCore/Include -I${ZEN_RHI_INCLUDE_DIR} --depfile ${SPIRV}.d
            DEPENDS ${GLSL}
            DEPFILE ${SPIRV}.d
            VERBATIM)
        list(APPEND SPIRV_BINARY_FILES ${SPIRV})
        if(SHADER_SOURCE MATCHES "GL_EXT_ray_query" AND NOT SHADER_SOURCE MATCHES "gl_EnableOpacityMicromapEXT")
            set(MICROMAP_SPIRV "${SHADER_SPV_PATH}/${RELATIVE_FILE_PATH}/${FILE_NAME}${VARIANT_SUFFIX}.omm.spv")
            add_custom_command(
                OUTPUT ${MICROMAP_SPIRV}
                COMMAND ${GLSL_VALIDATOR} --target-env spirv1.4 -V -DZEN_OPACITY_MICROMAP=1 ${VARIANT_DEFINITIONS} ${GLSL} -o ${MICROMAP_SPIRV}
                        -I${PROJECT_SOURCE_DIR}/ZenCore/Include -I${ZEN_RHI_INCLUDE_DIR} --depfile ${MICROMAP_SPIRV}.d
                DEPENDS ${GLSL}
                DEPFILE ${MICROMAP_SPIRV}.d
                VERBATIM)
            list(APPEND SPIRV_BINARY_FILES ${MICROMAP_SPIRV})
            string(APPEND ZEN_MICROMAP_SHADER_PATHS "    \"${RELATIVE_FILE_PATH}/${FILE_NAME}${VARIANT_SUFFIX}.spv\",\n")
        endif()
    endforeach()
endforeach (GLSL)

# Keep runtime module selection tied to the variants actually produced by this build.
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ZenOpacityMicromapShaders.h" CONTENT
    "#pragma once\nnamespace zen::rc\n{\ninline constexpr const char* kOpacityMicromapShaderFiles[] = {\n${ZEN_MICROMAP_SHADER_PATHS}};\ninline constexpr const char* kHitStreamShaderFiles[] = {\n${ZEN_HIT_STREAM_SHADER_PATHS}};\ninline constexpr const char* kInvocationReorderShaderFiles[] = {\n${ZEN_INVOCATION_REORDER_SHADER_PATHS}};\n}\n")
target_include_directories(ZenCore PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

add_custom_target(
    SpvShaders
    DEPENDS ${SPIRV_BINARY_FILES}
    SOURCES ${ZEN_SHADER_FILES}
)

## Add a custom command to delete the output file before building the shader target
#add_custom_command(
#    TARGET zen_shaders
#    PRE_BUILD
#    COMMAND ${CMAKE_COMMAND} -E remove ${SPIRV_BINARY_FILES}
#    COMMENT "Deleting shader output file"
#)


add_dependencies(ZenCore SpvShaders)
if (WIN32)
    target_compile_definitions(ZenCore PUBLIC NOMINMAX)
endif ()
target_compile_definitions(ZenCore PUBLIC SPV_SHADER_PATH="${SHADER_SPV_PATH}")

set(ZEN_TEXTURE_PATH ${PROJECT_SOURCE_DIR}/Data/Textures/)
target_compile_definitions(ZenCore PUBLIC ZEN_TEXTURE_PATH="${ZEN_TEXTURE_PATH}")
target_compile_definitions(ZenCore PUBLIC ZEN_CONFIG_PATH="${PROJECT_SOURCE_DIR}/Data/engine.cfg")

# Backend headers and third-party includes never propagate through the engine API.
target_include_directories(ZenCore PRIVATE Source)

# The window adapter boundary for backend-specific integrations outside ZenCore: the
# ImGui platform bridge and native window tests. It exposes only that header and the
# selected backend's headers, not ZenCore's other private sources.
add_library(ZenWindowBackendInternal INTERFACE)
target_include_directories(ZenWindowBackendInternal INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/Internal/Include)
target_link_libraries(ZenWindowBackendInternal INTERFACE zen_window_backend)
target_link_libraries(ZenCore PRIVATE ZenWindowBackendInternal)
if (ZEN_WINDOW_BACKEND STREQUAL "SDL3")
    target_sources(ZenCore PRIVATE Source/Platform/SDLWindow.cpp)
    if (APPLE)
        # OBJCXX is enabled by the top-level project for consumers that link ZenCore.
        target_sources(ZenCore PRIVATE Source/Platform/SDLWindowCocoa.mm)
        target_link_libraries(ZenCore PRIVATE "-framework AppKit")
    endif ()
else ()
    target_sources(ZenCore PRIVATE Source/Platform/GlfwWindow.cpp Source/Platform/GlfwWindowFrame.cpp)
    if (WIN32)
        target_link_libraries(ZenCore PRIVATE comctl32 dwmapi)
    endif ()
endif ()
