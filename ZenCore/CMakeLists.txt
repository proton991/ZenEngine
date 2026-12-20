set(ZEN_CORE_HEADERS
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
    Include/Math/Finite.h
    Include/AssetLib/SceneModelCatalog.h
    Include/AssetLib/Types.h

    Include/Utils/Errors.h

    Include/Graphics/Types/Frustum.h

    Include/Graphics/RenderCore/RenderConfig.h
    Include/Graphics/RenderCore/RenderCoreDefs.h
    Include/Graphics/RenderCore/RenderingSettings.h
    Include/Graphics/RenderCore/RenderScene.h
    Include/Graphics/RenderCore/ResidencyBudget.h
    Include/Graphics/RenderCore/SceneLighting.h
    Include/Graphics/RenderCore/ScenePresentation.h
    Include/Graphics/RenderCore/SceneRendering.h
    Include/Graphics/RenderCore/SpatialTextureSampling.h
    Include/Graphics/RenderCore/TextureManager.h
    Include/Graphics/RenderCore/TextureStreaming.h
    Include/Graphics/RenderCore/StreamingView.h
    Include/Graphics/RenderCore/TextureDemand.h
    Include/Graphics/RenderCore/TransparencySettings.h
    Include/Graphics/RenderCore/VoxelGISettings.h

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
    Include/Systems/WorldActors.h

    Include/Platform/FileSystem.h
    Include/Platform/InputController.h
    Include/Platform/NativeWindow.h
    Include/Platform/Timer.h
    Include/Platform/ConfigLoader.h
)

set(ZEN_CORE_SOURCES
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
    Source/AssetLib/WorldPartition.cpp
    Source/AssetLib/WorldStream.cpp
    Source/AssetLib/WorldLanding.cpp
    Source/AssetLib/SceneGeometryPages.cpp
    Source/AssetLib/SceneImporter.cpp
    Source/AssetLib/SceneModelCatalog.cpp

    Source/Graphics/RenderCore/RenderConfig.cpp
    Source/Graphics/RenderCore/RenderingSettings.cpp
    Source/Graphics/RenderCore/RenderScene.cpp
    Source/Graphics/RenderCore/WorldStreaming.cpp
    Source/Graphics/RenderCore/WorldModels.cpp
    Source/Graphics/RenderCore/WorldView.cpp
    Source/Graphics/RenderCore/RenderSceneGeometry.cpp
    Source/Graphics/RenderCore/GeometryStreaming.cpp
    Source/Graphics/RenderCore/RenderSceneResources.cpp
    Source/Graphics/RenderCore/RenderSceneTextures.cpp
    Source/Graphics/RenderCore/GeometryPagePool.cpp
    Source/Graphics/RenderCore/StreamingView.cpp
    Source/Graphics/RenderCore/ResidencyBudget.cpp
    Source/Graphics/RenderCore/SceneCapture.cpp
    Source/Graphics/RenderCore/SceneLighting.cpp
    Source/Graphics/RenderCore/ScenePresentation.cpp
    Source/Graphics/RenderCore/SceneRendering.cpp
    Source/Graphics/RenderCore/ViewPipelines.cpp
    Source/Graphics/RenderCore/SpatialTextureSampling.cpp
    Source/Graphics/RenderCore/TextureManager.cpp
    Source/Graphics/RenderCore/TextureStreaming.cpp
    Source/Graphics/RenderCore/TextureDemand.cpp
    Source/Graphics/RenderCore/VoxelGISettings.cpp

    Source/SceneGraph/Scene.cpp
    Source/SceneGraph/SceneAnimation.cpp
    Source/SceneGraph/SceneAnimationTarget.cpp
    Source/SceneGraph/Transform.cpp
    Source/SceneGraph/Camera.cpp

    Source/Systems/SceneEditor.cpp
    Source/Systems/WorldActors.cpp

    Source/Platform/FileSystem.cpp
    Source/Platform/WindowSurface.cpp
    Source/Platform/NativeWindow.cpp
    Source/Platform/InputController.cpp
)

add_library(ZenCore)
if(WIN32)
    target_sources(ZenCore PRIVATE Source/Platform/Win32CommandLine.cpp)
endif()
target_sources(ZenCore PRIVATE
    Source/Runtime/NavigationCamera.cpp
    Source/Runtime/PipelineCacheFile.cpp
    Source/Runtime/RuntimeLaunchSettings.cpp
)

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
target_link_libraries(ZenRenderCoreTestSources INTERFACE ZenRender::RenderCore ZenRHI::Core ZenFoundation::Foundation ZenAsset::Reader zen_asset_kernels)
target_include_directories(ZenRenderCoreTestSources INTERFACE "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/Source")
target_sources(ZenRenderCoreTestSources INTERFACE
    Source/AssetLib/AssetHash.cpp
    Source/AssetLib/ImageAsset.cpp
    Source/AssetLib/SurfaceGeometry.cpp
    Source/Graphics/RenderCore/SpatialTextureSampling.cpp
    Source/Graphics/RenderCore/TextureManager.cpp
    Source/Graphics/RenderCore/SceneLighting.cpp
    Source/Graphics/RenderCore/RenderingSettings.cpp
    Source/Graphics/RenderCore/VoxelGISettings.cpp
    Source/Graphics/RenderCore/RenderSceneResources.cpp
    Source/Graphics/RenderCore/RenderSceneTextures.cpp
    Source/Graphics/RenderCore/GeometryPagePool.cpp
    Source/Graphics/RenderCore/StreamingView.cpp
    Source/Graphics/RenderCore/ResidencyBudget.cpp
    Source/Graphics/RenderCore/TextureStreaming.cpp
)
target_link_libraries(ZenCore PUBLIC ZenRender::RenderCore ZenRHI::ZenRHI ZenFoundation::Foundation)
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
set(SHADER_SPV_PATH "${PROJECT_SOURCE_DIR}/Data/SpvShaders")
zen_render_compile_shaders(SpvShaders "${SHADER_SPV_PATH}" "${PROJECT_SOURCE_DIR}/Data/Shaders")
add_dependencies(ZenCore SpvShaders)
if (WIN32)
    target_compile_definitions(ZenCore PUBLIC NOMINMAX)
endif ()
target_compile_definitions(ZenCore PUBLIC SPV_SHADER_PATH="${SHADER_SPV_PATH}/")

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
