add_library(ZenAppRuntime STATIC RuntimeWindow.cpp)
target_include_directories(ZenAppRuntime PUBLIC Include)
target_link_libraries(ZenAppRuntime PUBLIC ZenCore)

if(ZEN_BUILD_RUNTIME_UI OR ZEN_BUILD_EDITOR)
    add_library(ZenAppRuntimeUI STATIC RuntimeOverlay.cpp)
    target_include_directories(ZenAppRuntimeUI PUBLIC Include)
    target_link_libraries(ZenAppRuntimeUI PUBLIC ZenAppRuntime ZenSessionUI)
endif()

if(ZEN_BUILD_APP)
    add_executable(ZenApp Main.cpp RuntimeApplication.cpp RuntimeApplication.h RuntimeLog.cpp RuntimeLog.h
                          RuntimeMemoryProfile.cpp RuntimeMemoryProfile.h RuntimeResidencyTrace.cpp RuntimeResidencyTrace.h
                          GroundTruthBatch.cpp GroundTruthBatch.h RuntimeJson.cpp RuntimeJson.h CameraPath.cpp CameraPath.h
                          LightPath.cpp LightPath.h)
    target_include_directories(ZenApp PRIVATE "${PROJECT_SOURCE_DIR}/ZenCore/Source")
    zen_add_version(ZenApp ZenEngine "${PROJECT_SOURCE_DIR}" "${PROJECT_VERSION}")
    zen_add_version(ZenApp ZenAssetProcessor "${ZEN_ASSET_PROCESSOR_SOURCE}" "${ZEN_ASSET_PROCESSOR_VERSION}")
    foreach(companion IN ITEMS ZenTest ZenSample)
        zen_add_version(ZenApp ${companion} "${PROJECT_SOURCE_DIR}/${companion}" "")
    endforeach()
    target_link_libraries(ZenApp PRIVATE ZenAppRuntime simdjson)
    if(ZEN_BUILD_RUNTIME_UI)
        target_link_libraries(ZenApp PRIVATE ZenAppRuntimeUI)
        target_compile_definitions(ZenApp PRIVATE ZEN_RUNTIME_DIAGNOSTICS_UI=1)
    endif()
    target_compile_features(ZenApp PRIVATE cxx_std_20)
    add_dependencies(ZenApp SpvShaders)
endif()
