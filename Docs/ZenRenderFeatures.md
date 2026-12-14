# Scene features in ZenEngine

ZenRender defines the scene pipeline in [ScenePipeline.cpp](../ZenRender/Source/Renderer/ScenePipeline.cpp). Start at `CreateScenePipeline` to see the registered feature types, connections and final color. [RendererServer](../ZenRender/Source/Renderer/RendererServer.cpp) selects the view and asks `Renderer` to append the features to the current frame graph.

The engine links `ZenRender::RenderCore` for the full scene renderer. In the [source tree](../ZenRender/README.md#source-layout), look under `Renderer/` for composition, `Scene/` for the inputs a host must provide and [Features/](../ZenRender/Source/Features/) for pass declarations. GI implementations live in [Features/GI/](../ZenRender/Source/Features/GI/). C++ and shaders share data definitions in [Features/Shared/](../ZenRender/Include/ZenRender/Features/Shared/).

The pipeline has 18 feature instances. The eight [GI features](../ZenRender/Include/ZenRender/Features/GI/GIFeatures.h) share the visibility and lighting data declared in [SceneInputs.h](../ZenRender/Include/ZenRender/Features/SceneInputs.h). A feature can skip work for a view and still supply a valid downstream input. For example, PixelGather forwards the completed probe result when the probe path runs.

The [standalone module guide](../ZenRender/Docs/RenderCore.md) explains the data boundary. The [editor guide](../ZenEditor/README.md#feature-graph-and-rdg-viewer) covers visual editing and preview. ZenCore selects settings and converts its assets to [SceneResources](../ZenRender/Include/ZenRender/Scene/SceneResources.h). ZenRender owns the scene services, validates previews and registers the standard shaders for each device. The application owns the server and destroys it before the device. The [standalone example](../ZenRender/Example/StockScene.cpp) exercises the same 18-feature pipeline without ZenCore.

## One frame

1. `RenderDevice` prepares the frame slot and viewport. `RendererServer` refreshes any recreated attachments, updates the scene and registers each new `RenderView::historyId` once. Each registered view has its own feature instances.
2. The server passes the view to `RenderDevice::DispatchFrame`. After `Begin`, the device calls `Renderer::Build` with the open graph, view ID, [scene services and presentation data](../ZenRender/Include/ZenRender/Features/SceneInputs.h), view and skybox switch. ZenRender validates the bindings, follows the configured connections and labels the passes. The application can skip drawing the skybox on frames that already have workspace color. Turning off the **visible** setting in a scene instead clears the background and also hides it in the HDR forward path. Environment lighting remains enabled.
3. The device finalizes the graph and owns submission. Precache prepares the graph without advancing temporal histories. On a live frame, the device executes the graph and handles any presentation. The server reports the result to the existing history owners, including visibility work attempted before a fallback to PBR. Submission and GPU completion remain distinct.

The scene and overlay share one graph. A feature that fails after declaring work invalidates that build. The next frame can start a new build. The editor keeps its last successful scene capture across failed and presentation-only frames.

## Inspecting the pipeline

Open the editor's render graph and search by pass name or feature instance. The inspector shows the instance. Two features may emit passes with the same name. Selection follows the feature, pass type, name and occurrence as optional work appears or disappears.

| Feature instance | Responsibility |
| --- | --- |
| [Workspace](../ZenRender/Source/Features/WorkspaceFeature.cpp) | Select the scene texture or back buffer. Clear the workspace when needed. |
| [Visibility](../ZenRender/Source/Features/GI/VisibilityFeature.cpp) | Record visibility preparation and check shadow resources before choosing the GBuffer layout. |
| [Skybox](../ZenRender/Source/Features/SkyboxFeature.cpp) | Prepare the environment and publish sky visibility. Draw the background when forward lighting does not replace it. |
| [SceneCulling](../ZenRender/Source/Features/SceneCullingFeature.cpp) | Select visible draws and supply indirect arguments. |
| [GBuffer](../ZenRender/Source/Features/GBufferFeature.cpp) | Record geometry passes and publish surface, depth and receiver textures. |
| [Voxelization](../ZenRender/Source/Features/GI/VoxelizationFeature.cpp) | Update the voxel representation when required. |
| [Shadows](../ZenRender/Source/Features/ShadowFeature.cpp) | Render shadow maps for lighting or inspection. |
| [VoxelRadiance](../ZenRender/Source/Features/GI/VoxelRadianceFeature.cpp) | Update voxel opacity, sky irradiance and radiance. |
| [WorldRadianceCache](../ZenRender/Source/Features/GI/WorldRadianceCacheFeature.cpp) | Prepare the per-view gather state and record applicable world cache work. |
| [ScreenProbe](../ZenRender/Source/Features/GI/ScreenProbeFeature.cpp) | Place, trace and filter screen probes. |
| [GlossyReflections](../ZenRender/Source/Features/GI/GlossyReflectionsFeature.cpp) | Trace and filter reflections for the probe path. |
| [ScreenProbeGather](../ZenRender/Source/Features/GI/ScreenProbeGatherFeature.cpp) | Gather the probe and reflection signals and record probe history. |
| [PixelGather](../ZenRender/Source/Features/GI/PixelGatherFeature.cpp) | Record the pixel path when selected or forward the completed probe result. |
| [Lighting](../ZenRender/Source/Features/LightingFeature.cpp) | Compute light visibility and shade deferred surfaces. |
| [Forward](../ZenRender/Source/Features/ForwardFeature.cpp) | Sort, cull and draw forward surfaces, including transmission and scattering. |
| [ToneMapping](../ZenRender/Source/Features/ToneMappingFeature.cpp) | Resolve the display color, light markers and requested captures. |
| [Debug](../ZenRender/Source/Features/DebugFeature.cpp) | Present the selected diagnostic or leave the final color in place. |
| [Presentation](../ZenRender/Source/Features/PresentationFeature.cpp) | Compose the application overlay when present. Offscreen rendering can finish on the scene texture. |

Each feature declares its contract in `Type()`. Its `Build()` method can emit zero, one or many passes using `build.Graph()`. The connections above order feature construction. RDG still derives GPU dependencies from pass accesses. For example, a screen probe pass remains individually visible inside GI. In a mixed frame Lighting prepares the background and shades opaque surfaces, Forward records the ordered draws, and ToneMapping resolves the result.

## Extending the pipeline

Keep scene policy and resource ownership in ZenCore. Declare typed ports and a factory, then connect a named instance to its inputs. Publish graph handles for textures and buffers. A borrowed host value must live through its last consumer. The scene features store intermediate values on the producing instance and refresh them on each build. A deferred callback needs its own valid storage through execution.

[SkyboxFeature](../ZenRender/Source/Features/SkyboxFeature.cpp) is a small example. It prepares the environment and publishes the color handle and sky visibility. When forward lighting supplies a full-view HDR background, it leaves the color target untouched for tone mapping. Standalone skybox builds and partial views keep the draw or clear. The environment service can prepare textures outside a scene frame. [GBufferFeature](../ZenRender/Source/Features/GBufferFeature.cpp) illustrates sharing several handles in a typed value. Consumers use the returned textures directly.

Use an explicit `RenderGraph&` for helpers that declare work. The frame device selects the current graph for a scene or its precache. The host can separately prepare static acceleration structures and initialize probe histories during loading. A diagnostic view can skip lighting. In that case the server leaves the previous view's hybrid history untouched.

Applications that own their own frame graph can use the same [embedded build API](https://github.com/proton991/ZenRender/blob/main/Docs/Renderer.md). The caller owns graph finalization, submission and history updates. The standalone `Prepare` and `Render` entry points remain available for applications delegating those operations to ZenRender.

The [unit fixture](../ZenTest/RenderCore/Unit/RenderCoreUnitFixture.cpp) shows how to configure just Workspace and Skybox. The environment import test renders that pipeline into a caller-owned graph. The [offscreen GPU test](../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl) checks feature labels and pass dependencies for several GI paths and verifies that inspecting a shadow in a second view preserves the first view's history.

C++ and the editor share the same typed definition and compiler. The editor loads the native types from the supplied scene pipeline. Its scene preview additionally checks that the required writers feed Presentation. An optional probe result has a different pin type from final lighting, so an edit cannot bypass the pixel path by binding the provisional result directly to Lighting.

See the [captured pass breakdown](ZenRenderFeatureGraphPlan.md#gi-pass-count-in-zeneditor) for the screen probe frame. Language syntax is deferred. The next GI investigation starts with selecting a scene, camera and target artifact before changing the pass list or shading.

## Original migration checks

The migration uses [ZenRender `1431140`](https://github.com/proton991/ZenRender/commit/1431140) and [ZenTest `93a6f2f`](https://github.com/proton991/ZenTest/commit/93a6f2f). In the source build, all 20 Debug unit and policy entries passed. Release passed 18 unit, 4 policy and 11 GPU entries with `ZENTEST_GPU_FULL_MATRIX=1`. Some labels overlap. A separate engine configuration compiled 34 translation units, including every scene feature, against the installed Renderer package.

The Release PR run failed in visual validation. It passed 124 of 163 checks. Materials passed 42/71, specular reflections 5/14 and HDR sun and shadows 12/13. The other four playgrounds passed all checks. All 1,392 compiled shaders matched the previous integration run.

Of the 39 failures, 38 were also present before the feature split. The additional `roughness_ladder/studio/tile_r15` check measured mean FLIP 0.09571 against a 0.095 limit. Four repeats measured 0.09970, 0.09153, 0.08923 and 0.09001. The [earlier control runs](ZenRenderVerification.md) also crossed the threshold. These samples establish variability but leave any change in failure rate unresolved. No oracle threshold changed.

The migration preserves GI algorithms and the tested GI pass lists. Some independent forward initialization and sorting work moved into Forward after Lighting in declaration order. The graph schedules it according to resource dependencies. GI pass reduction and image-quality fixes remain separate work.
