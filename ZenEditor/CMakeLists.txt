if(NOT ZEN_BUILD_ASSET_TOOLS)
  message(FATAL_ERROR "ZenEditor requires ZEN_BUILD_ASSET_TOOLS; disable ZEN_BUILD_EDITOR for a runtime-only build")
endif()

# Each library has its own include root, so a layer cannot include headers of a layer
# it does not link. Dependencies point downward: UI -> Services -> Render -> Model.

# Editor state, read-only scene queries, selection, actions and preferences.
# No window, GPU device or UI toolkit.
add_library(ZenEditorModel STATIC
  Model/Source/EditorRenderingState.cpp
  Model/Source/FeatureGraphDocument.cpp
  Model/Source/RenderGraphCaptureState.cpp
  Model/Source/EditorActions.cpp
  Model/Source/EditorEnvironment.cpp
  Model/Source/EditorLog.cpp
  Model/Source/EditorPreferences.cpp
  Model/Source/EditorScene.cpp
  Model/Source/EditorSelection.cpp
  Model/Source/EditorText.cpp
  Model/Source/InspectorNavigation.cpp
  Model/Source/NodeInspection.cpp
  Model/Source/SceneAssets.cpp
  Model/Source/ViewAxes.cpp)
target_include_directories(ZenEditorModel PUBLIC Model/Include)
target_link_libraries(ZenEditorModel PUBLIC ZenCore ZenEngineAssetTools PRIVATE ZenAsset::Reader)

# GPU publication, offscreen images, selection overlay, picking and previews.
# Reads the model and never changes it.
add_library(ZenEditorRender STATIC
  Rendering/Source/EditorShaders.cpp
  Rendering/Source/EditorViewport.cpp
  Rendering/Source/MeshPreviewRenderer.cpp)
target_include_directories(ZenEditorRender PUBLIC Rendering/Include)
target_link_libraries(ZenEditorRender PUBLIC ZenEditorModel)

# Transactions that span the model and render services, and the core actions.
add_library(ZenEditorServices STATIC Services/Source/EditorController.cpp Services/Source/AssetPreprocessor.cpp)
if (NOT TARGET ZenAsset::Compiler)
  message(FATAL_ERROR "ZenEditor preprocessing requires the ZenAsset Compiler component")
endif ()
target_compile_definitions(ZenEditorServices PRIVATE ZEN_ASSET_COMPILER_PATH="$<TARGET_FILE:ZenAsset::Compiler>")
add_dependencies(ZenEditorServices ZenAsset::Compiler)
target_include_directories(ZenEditorServices PUBLIC Services/Include)
target_link_libraries(ZenEditorServices PUBLIC ZenEditorRender ZenAppRuntime PRIVATE ZenAsset::Processor)

# Native title-bar and system menu behavior; no UI toolkit types.
add_library(ZenEditorPlatform STATIC Platform/Source/EditorWindowChrome.cpp)
if (APPLE)
  target_sources(ZenEditorPlatform PRIVATE
    Platform/Source/EditorMenuBarCocoa.mm
    Platform/Source/EditorApplicationIconCocoa.mm)
  target_link_libraries(ZenEditorPlatform PRIVATE "-framework AppKit")
else ()
  target_sources(ZenEditorPlatform PRIVATE
    Platform/Source/EditorMenuBar.cpp
    Platform/Source/EditorApplicationIcon.cpp)
endif ()
target_include_directories(ZenEditorPlatform PUBLIC Platform/Include)
target_link_libraries(ZenEditorPlatform PUBLIC ZenEditorModel)

# The ImGui frontend: workspace, panels, theme and input translation.
add_library(ZenEditorUI STATIC
  ImGui/Source/EditorLayout.cpp
  ImGui/Source/FeatureGraphCanvas.cpp
  ImGui/Source/FeatureGraphView.cpp
  ImGui/Source/RenderGraphView.cpp
  ImGui/Source/RenderGraphCanvas.cpp
  ImGui/Source/RenderGraphLayout.cpp
  ImGui/Source/EditorPanel.cpp
  ImGui/Source/EditorShortcuts.cpp
  ImGui/Source/EditorTheme.cpp
  ImGui/Source/EditorWidgets.cpp
  ImGui/Source/EditorWorkspace.cpp
  ImGui/Source/InspectorNavigationWidget.cpp
  ImGui/Source/SceneLoadingDialog.cpp
  ImGui/Source/SceneProcessingWidget.cpp
  ImGui/Source/MeshPreviewWidget.cpp
  ImGui/Source/SceneViewOverlays.cpp
  ImGui/Source/LightMoveWidget.cpp
  ImGui/Source/Panels/AssetsPanel.cpp
  ImGui/Source/Panels/PreprocessPanel.cpp
  ImGui/Source/Panels/CameraSettingsPanel.cpp
  ImGui/Source/Panels/HierarchyPanel.cpp
  ImGui/Source/Panels/InspectorPanel.cpp
  ImGui/Source/Panels/OutputPanel.cpp
  ImGui/Source/Panels/RenderSettingsPanel.cpp
  ImGui/Source/Panels/ScenePanel.cpp)
target_include_directories(ZenEditorUI PUBLIC ImGui/Include PRIVATE ImGui/Source)
FetchContent_GetProperties(zen_imgui SOURCE_DIR ZEN_EDITOR_IMGUI_SOURCE_DIR)
target_sources(ZenEditorUI PRIVATE "${ZEN_EDITOR_IMGUI_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp")
target_compile_definitions(ZenEditorUI PRIVATE ZEN_EDITOR_FONT_PATH="${ZEN_EDITOR_IMGUI_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf")
target_link_libraries(ZenEditorUI PUBLIC ZenEditorServices ZenEditorPlatform ZenImGui)

add_executable(zen_editor App/Main.cpp App/EditorApplication.cpp App/RenderGraphWindow.cpp)
target_link_libraries(zen_editor PRIVATE ZenAppRuntimeUI ZenEditorUI)

if (APPLE)
  set_target_properties(zen_editor PROPERTIES
    MACOSX_BUNDLE TRUE
    OUTPUT_NAME ZenEditor
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/App/Info.plist.in"
    MACOSX_BUNDLE_BUNDLE_NAME ZenEditor
    MACOSX_BUNDLE_GUI_IDENTIFIER org.zenengine.editor
    MACOSX_BUNDLE_ICON_FILE ZenEditor.icns
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}")
  target_sources(zen_editor PRIVATE App/ZenEditor.icns)
  set_source_files_properties(App/ZenEditor.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  add_custom_command(TARGET zen_editor POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E rm -f "$<TARGET_BUNDLE_DIR:zen_editor>/../zen_editor"
    COMMAND "${CMAKE_COMMAND}" -E create_symlink
      "$<TARGET_FILE:zen_editor>" "$<TARGET_BUNDLE_DIR:zen_editor>/../zen_editor"
    VERBATIM)
endif ()

if (WIN32)
  enable_language(RC)
  configure_file(App/ZenEditor.rc.in "${CMAKE_CURRENT_BINARY_DIR}/ZenEditor.rc" @ONLY)
  target_sources(zen_editor PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ZenEditor.rc")
endif ()

# EditorPreviewTest compiles this window into its own executable.
add_library(ZenEditorPreviewSources INTERFACE)
target_sources(ZenEditorPreviewSources INTERFACE App/RenderGraphWindow.cpp)
