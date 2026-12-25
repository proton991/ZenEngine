add_library(ZenEngineAssetTools STATIC
    Include/AssetTools/SceneTools.h
    Source/SceneSourceImporter.cpp
    Source/ProcessedSourceImport.h
    Source/SceneTools.cpp
    Source/SceneAssetCache.cpp
    Source/SceneAssetCache.h
)
target_compile_features(ZenEngineAssetTools PUBLIC cxx_std_20)
target_include_directories(ZenEngineAssetTools
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Include"
    PRIVATE "${PROJECT_SOURCE_DIR}/ZenCore/Source"
)
target_compile_definitions(ZenEngineAssetTools PRIVATE ZEN_SCENE_CACHE_PATH="${PROJECT_SOURCE_DIR}/Cache/SceneAssets")
target_link_libraries(ZenEngineAssetTools PUBLIC ZenCore PRIVATE ZenAsset::Processor)
