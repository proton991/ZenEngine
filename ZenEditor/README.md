# ZenEditor scene viewer

The editor supports glTF, GLB, FBX, OBJ/MTL and `.zenasset` inspection and a unified **Rendering** panel for lighting,
GI, rendering algorithms and framebuffer diagnostics. Milestones 1–4 of the
[rendering plan](../Docs/ZenEditorRenderingPlan.md) are implemented. Scene and asset
authoring remain deferred. The [Run, Pause and Quit plan](../Docs/ZenEditorRunSessionPlan.md)
supersedes milestone 4's original player proposal. Run moves the current scene into
a separate play window in the editor process. Pause/Resume controls scene time and
rendering; Quit Play returns it to the editor. Rendering preset files belong to milestone 5.

![Running maximized ZenEditor](../Docs/Imgs/zeneditor-sdl3.png)

## Preprocess models

Open **File → Preprocess Models…** to prepare one or several glTF, GLB, FBX or OBJ
files, or to build an existing version 2 JSON placement manifest. Choose **Model list**
to add sources with **Browse model…** or a model path, choose an output folder with
**Browse folder…** (or enter its path), enter a scene name, then choose **Preprocess models**.
Choose **Placement manifest (v2 JSON)** to enter a manifest path or select one with
**Browse manifest…**, then choose **Build manifest**. Manifest mode validates version 2
JSON with the asset processor's manifest reader, passes the original manifest path to
the compiler so relative source paths stay intact, leaves the manifest file untouched,
and uses its `outputDirectory` and `assembly` name.
**Open processed scene** loads the built `.zenscene` after the compiler succeeds. The
dockable page also appears in the Panels menu.

The compiler runs in a separate process, with a progress bar, current build stage,
cancellation and a compiler log on the page. Progress follows completed build
milestones; it is not an estimate of remaining time. **Import workers** sets the
maximum CPU threads used within one model's import. **Planning budget (MiB)**
(default 64, positive) sets the `--planning-budget` allowance for manifest and
assembly planning metadata in both modes, independently of compiler job and total
memory budgets. For Harbor Ward, use **256 MiB** and **6** import workers.
Hover either control for details. Models are processed sequentially.
Imported lights are preserved; their runtime controls belong in **Rendering**, not
the preprocessing page.

Outputs are a `.zenscene` assembly and reusable `.zenasset` files
in `models/`; keep them together. Models retain their authored coordinates.
Unchanged jobs reuse their previously published packages.

**Compress textures with quality checks** starts enabled. The batch compiler generates
mipmaps and attempts BC7 for color and data, BC5 for eligible normals and BC4 for
occlusion. It preserves texture resolution and uses the original pixels when a
quality check fails. Clear the checkbox to preserve every source pixel. Both modes
keep geometry precision and use lossless package storage and vertex-fetch optimization.

Native loading now uses temporary CPU image leases and transfers static geometry
ownership. Existing native packages need no recook. See the
[memory measurements and limits](../Docs/ScenePreprocessingAndMemory.md).

When GI is selected, the scene view reports **Preparing GI…**, **GI active.
Refining lighting…**, or **GI ready** beside the FPS and frame time in the right-aligned toolbar readout
above the scene image, without an extra status row.
Long messages are clipped with a tooltip in narrow docks. Renderer fallback reports
that GI is unavailable instead of claiming it is ready. Hardware-only GI does not
build the unused Compute distance field, and switching to it frees an unfinished
build's temporary storage. Compute preparation uses bounded batches
and a 1 GiB temporary field budget without reducing field resolution or coverage.

## Build and launch

From a Visual Studio developer terminal on Windows:

```powershell
cmake --preset x64-windows-msvc-debug
cmake --build build/x64-windows-msvc-debug --target zen_editor ZenApp
.\build\x64-windows-msvc-debug\bin\zen_editor.exe
```

`ZEN_BUILD_APP=ON` includes `ZenApp`, linked to ZenCore and optionally ZenAppRuntimeUI.
For native acceptance checks, `MakeRuntimeFixture` writes a small processed package
and complete `.zenrender` snapshot:

```powershell
cmake --build build/x64-windows-msvc-debug --target ZenApp MakeRuntimeFixture
.\build\x64-windows-msvc-debug\bin\MakeRuntimeFixture.exe build/runtime-acceptance
.\build\x64-windows-msvc-debug\bin\ZenApp.exe --setup=build/runtime-acceptance/scene.zenrender --frames=3 --fixed-step --capture=build/runtime-acceptance/scene.ppm
```

The runtime supports `--rhi=inline|threaded`, `--profile=<prefix>` and
`--start-paused`. Space pauses/resumes the same scene; Escape closes the runtime.
Start-paused submits one scene frame at time zero. Camera navigation matches the
editor: right-drag with WASDQE, Alt-left-drag orbit, middle-drag pan, wheel dolly
and Shift for faster movement. Captures exclude presentation and UI.
Profile output uses `<prefix>.rdg.log`, `<prefix>.summary.json`, and a resolved
`<prefix>.setup.zenrender`. The summary records both render and framebuffer sizes
and the actual fullscreen state.
The setup supplies renderer configuration explicitly; ZenApp does not read or
create the source-tree `engine.cfg`. Full runtime output is written beside the setup
as a `.log` file. The standalone app has no editor IPC channel. The editor's play
window maintains its own diagnostics log view; Clear leaves Editor Output intact.
The popup displays scene frame/time, CPU graph statistics and shared GPU memory.
Per-pass GPU timings remain in the editor and standalone profile output until
the shared executor can attribute them to individual presentation windows.

ZenApp starts fullscreen by default. `--fullscreen` / `--fullscreen=1` and
`--windowed` / `--fullscreen=0` override the setup. `--width=N --height=N` select
the render size and the initial windowed size; fullscreen keeps the native display
mode. Omit those dimensions to use the setup's **Match play window** policy.
The [SDL fullscreen operation](https://wiki.libsdl.org/SDL3/SDL_SetWindowFullscreen)
is synchronized before creating the presentation viewport.

Application performance profiling uses **ZenApp.exe** with a prepared setup and
explicit startup arguments. Use `--backend=compute|hardware`,
`--async-compute=0|1`, `--rhi=inline|threaded`, `--vsync=0|1`,
`--validation=0|1`, `--no-ui`, `--gpu-markers`, and `--disable-rt` as appropriate.
`--backend` selects the whole GI tier and preserves lighting enables. Compute uses
shadow maps; HW RT uses ray-traced shadows when `rtShadows` is enabled.
For example:

```powershell
.\build\x64-windows-msvc-release\bin\ZenApp.exe --setup=scene.zenrender --fullscreen --width=3840 --height=2160 --backend=compute --async-compute=1 --rhi=threaded --vsync=0 --validation=0 --no-ui --gpu-markers --disable-rt
python Tools/profile_hybrid_gi.py --setup=scene.zenrender --backend=compute --output=build/nsight-zenapp-compute
python Tools/profile_hybrid_gi.py --setup=scene.zenrender --backend=hardware --output=build/nsight-zenapp-hardware
```

The Nsight helper launches ZenApp directly, saves `application-command.json`, the
setup and input hashes, and rejects a fullscreen capture whose framebuffer does
not match the requested resolution. Enable a native 3840 × 2160 display before
using its default 4K settings. It does not edit `Data/engine.cfg`. Historical
demo-specific profiling scripts and results are not the application profiling
workflow; the earlier [4K report](../Docs/ComputeGI/NewSponza4KNsightProfile.md)
identifies its demo executable explicitly.
The [ZenApp New Sponza 4K profile](../Docs/ComputeGI/ZenAppNewSponza4KNsightProfile.md)
records direct 4K captures for both backends and native fullscreen acceptance checks.

[ZenAssetProcessor](https://github.com/proton991/ZenAssetProcessor) is a separate
dependency consumed through the root `ZenAssetProcessor/` submodule. Make changes
in its standalone repository, commit and push them there, then update the engine's
submodule to the published revision. `ZEN_UPDATE_SUBPROJECTS` controls updates
during configuration. `ZEN_ASSET_PROCESSOR_SOURCE_DIR` optionally selects another
checkout; leave it empty to use the submodule.

For a Release build, use `x64-windows-msvc-release` in both commands. To consume an
installed library, pass `-DZEN_ASSET_PROCESSOR_SOURCE_DIR=`,
`-DZEN_ASSET_PROCESSOR_USE_INSTALLED=ON` and its installation directory through
`CMAKE_PREFIX_PATH`. The installed-package option defaults to `OFF`; set it back
to `OFF` to return to GitHub consumption. Source import and
recooking link `ZenAsset::Processor` through `ZenEngineAssetTools`; the runtime
loads `.zenasset` packages through `ZenAsset::Reader`.

On macOS:

```sh
cmake --preset arm64-apple-clang-debug
cmake --build --preset arm64-apple-clang-debug --target zen_editor
build/arm64-apple-clang-debug/bin/ZenEditor.app/Contents/MacOS/ZenEditor
```

The CMake target stays `zen_editor`; its macOS output is `ZenEditor.app`, with
the executable at `ZenEditor.app/Contents/MacOS/ZenEditor`. IDE Run launches this
executable. The bundle supplies the ZenEditor name and logo for Finder and the
Dock. A `bin/zen_editor` symlink preserves existing direct launch commands and
replaces the previous standalone build artifact. To pass diagnostic arguments
directly, run `build/arm64-apple-clang-debug/bin/zen_editor --windowed`.

The editor starts maximized in normal desktop window mode. The window stays
hidden until initialization completes, then appears once at its final size. It
activates and brings its window to the front when launched from an IDE or terminal.
It uses the actual framebuffer dimensions for presentation and renders the offscreen
scene at a fixed 1920×1080, scaled to fit the Scene panel. Windows modal move/resize operations also redraw
both editor and play windows through a guarded event-pump callback; rendering never
re-enters during native calls made by frame submission. Use `--windowed` to start at 1440×900
instead. `--hidden` never shows the window, so a maximized start renders at the
restored 1440×900 size.

The editor uses platform-specific menus and window title bars:

- **Windows:** the editor draws minimize, maximize/restore, and close at the right.
  Drag the space after the menus to move the window; double-click it to
  maximize/restore. Window edges retain native resizing, and maximizing fills the
  monitor work area without covering the taskbar. Control requests are applied
  between frames before framebuffer resizing.
- **macOS:** the window uses a native title bar with the system close, minimize,
  and zoom buttons. File, Edit, View, Scene, and Help appear in the macOS system
  menu bar. The application menu includes Services, Hide, and Quit (Cmd+Q).
  Cocoa handles title-bar dragging and double-clicks, resizing, and full screen.
  Toolbar buttons stay in the editor's content below the title bar. Native menu
  dispatch, panel toggles, Cmd+O/Cmd+Q, window decoration, and basic MoltenVK
  presentation have been checked on macOS. Full migration acceptance still
  requires the interaction and display checks listed in the migration status.

Linux support is deferred.

Use `--scene=absolute/path/model.gltf` (or `.glb`, `.fbx`, `.obj` or `.zenasset`) to open an initial asset.
Source loads reuse a content-validated `.zenasset` cache in `Cache/SceneAssets`.
The editor starts with **Assets → Source processing → Desktop**. Raw model opens
use the same texture defaults as batch preprocessing, including BC7 quality 2.
The first open can take longer and use more CPU memory while textures are decoded
and encoded. Later opens reuse the cache when the inputs and settings match.
The Desktop and Reference profiles have separate cache keys.

### Opening a saved view automatically

Copy a trusted ZenApp setup to `SceneDefaults/<asset stem>.zenrender` under the
editor settings directory. For example, `SceneDefaults/BistroExterior.zenrender`
can serve both `BistroExterior.gltf` and `BistroExterior.zenasset` when the setup
names both files. The editor checks file identity against `sourcePath` or
`packagePath` and verifies the normalization center and scale. A different
asset with the same name keeps the usual overview.

For an ordinary Desktop source open, a Desktop setup also supplies the
texture processing settings recorded in its package metadata. This keeps
mipmaps and compression consistent with the package. The editor still imports
the actual source. An explicit source processing edit or **Recook from Source**
uses the settings in Assets. The draft stays independent of the saved view.

The saved view supplies the camera, fly speed, environment override, exposure,
contrast and tone curve. A camera explicitly selected in an assembly takes priority.
The editor keeps its GI policy, imported lights, material controls, TAA setting
and target size. Use an explicit environment texture path in the setup to
match a standalone sky. Opening an asset without a saved view restores the
session sky and tone settings. Remove the copy to stop applying it on open.

### Source processing

Choose **Reference** to keep the original pixels, or adjust individual Desktop
operations and quality limits under **Advanced processing**. The selection applies
to the next source open. **Scene → Recook from Source** (also in Assets)
reimports the current source with a snapshot of these settings, bypasses a cache
hit, and saves that result before preparing its replacement graphics resources.
Profile choices last for the session. Explicit `.zenasset` and `.zenscene` files load as stored.

Recooking runs on the source worker. The loading dialog reports cooking and cache
publication and offers cancellation. Failure or cancellation retains the active
scene; messages remain in Assets. A cancelled write before atomic publication
retains the previous package. Once a complete cache has been published,
cancellation can retain the old active scene while leaving the refreshed cache.
See [internal scene assets and caching](../Docs/SceneAssetFormat.md) for the file
contract, cache location and programmatic controls.
Without it the shell starts empty. An import failure keeps the current scene and
reports its error in Assets and Output, including failures of the initial asset.
File → Open (Cmd+O on macOS, Ctrl+O elsewhere, or the toolbar Open button) shows
the platform file picker, filtered from the registered scene formats, without blocking rendering. It
starts beside the most recent scene, otherwise in the configured `model_base_path`.
The GLFW fallback backend has no picker and asks for a path instead.
File → Open Recent lists the last ten
scenes that opened successfully; missing files are disabled, and Clear Recent
empties the list.

CPU import runs on a worker, sharing the engine's parallel mesh/image processing
pool. The loading dialog reports the current operation and processed input-file
counts and offers **Cancel**; running
jobs drain before their unpublished result is discarded. Cancellation during
graphics preparation also retains the current scene. Import warnings remain
available under **Assets → Import diagnostics** and in the status-bar tooltip.

`ZEN_BUILD_EDITOR` and `ZEN_BUILD_RUNTIME_UI` both default to `ON`.
Use `-DZEN_BUILD_EDITOR=OFF` to configure without the editor. Existing build trees
retain their cached option values; use `-DZEN_BUILD_EDITOR=ON` to enable it there.
All four combinations are supported. Both frontends use the same pinned
`v1.92.9b-docking` ImGui dependency. With both options off, core and samples have
no ImGui dependency. Only editor initialization enables docking.

The implementation uses SDL3 behind `platform::NativeWindow` and the engine's
RHI/RDG stack. The pinned SDL library is built statically; no SDL DLL deployment
is required. Use `-DZEN_WINDOW_BACKEND=GLFW` for the migration fallback.
See [migration status](../Docs/SDL3Migration.md) for validation and remaining macOS
acceptance work.
Shader, texture and engine configuration paths use the existing engine path
configuration and do not depend on the launch working directory.

## Workspace and controls

The three center toolbar buttons are **Run / Resume**, **Pause** and **Quit Play**.
Run applies the complete valid Rendering draft, including pending Apply changes,
and opens **ZenApp [Debug/Release]**. Both windows share one process, render
device, scene, camera, geometry, textures, lighting and GI resources. It does not
launch a child process, export a package, reload the scene, or release/rebuild the scene just
to enter or leave Play. Build `zen_editor`; ZenApp is optional for this workflow.

The editor Scene panel shows a placeholder while Play owns the scene output. The
editor UI, Output, hierarchy and Inspector remain responsive. Scene navigation,
picking, mesh previews, Rendering/Camera edits, Open and Recook are locked until
Quit Play. Closing the play window or pressing Escape returns the existing scene
to the editor; its camera and animation state are retained. Closing the editor
also closes the play window. A play-window failure restores editor rendering when
the device remains usable; both windows share the same process failure boundary.

**Rendering > Run settings** in the sidebar controls **Start fullscreen**, render
size and VSync. Fullscreen is enabled by default for new ZenApp launches; clear
the checkbox to launch Play in a window. The setting applies when Play starts.
Fullscreen uses the display's current native resolution.
Matching the window is enabled by default and uses the exact framebuffer extent.
A fixed render size is fitted without stretching, with bars when aspect ratios
are different. While paused, resizing preserves and fits the last rendered image;
the render extent catches up on Resume. Pause stops scene time, animation, camera
navigation and scene/GI work while the controls remain responsive. Minimizing the
play window also suspends its scene work without accumulating elapsed time.
Minimizing the editor leaves a visible play window running.

**F1** toggles play diagnostics: Pause/Resume/Quit, frame/time, render extent,
UI frame timing, shared GPU allocations, GI/fallback status and editor output.
**Space** pauses/resumes; **Escape** returns to the editor. There is no child process
or IPC handshake in this path. `RuntimeWindow` in `ZenAppRuntime` owns presentation,
clock and camera input in both hosts; `RuntimeOverlay` in `ZenAppRuntimeUI` supplies
shared diagnostics. These libraries live under `ZenApp` and have no editor or
asset-tool dependency. The editor lends its existing `SceneRendering`,
`SceneRenderTarget` and camera; standalone `ZenApp.exe` loads/owns those resources
from its setup file. This keeps the runtime path reusable for a future export flow.
Right-drag look, Alt-left-drag orbit, middle-drag pan and wheel zoom use the same
screen-coordinate convention as the editor.

Windows integration coverage includes both RHI modes, scene/buffer identity,
first-frame PBR/depth/GI comparisons, pending draft application, pause retention,
window resize, minimize/restore, cancellation, repeated runs and return to the
editor. Native macOS behavior is untested.

- Drag panel tabs to dock; use View to hide/reopen panels or Reset Layout.
  The default layout reserves about 18% of the width for Hierarchy, 20% for the
  right panels and 30% of the height for Assets/Output. UI scale and small-window
  limits can increase those shares. Existing saved layouts are preserved; use
  **View > Reset Layout** to apply the new defaults. Resizing the editor preserves
  dock proportions so restoring a maximized window keeps the scene usable.
- Select hierarchy nodes or click scene geometry to synchronize the Inspector.
  Hierarchy search retains ancestors and includes nodes without meshes.
- Enable **Move lights** in the Scene toolbar, then left-drag a point or spot light's
  circular handle to move it across the current view. Orbit the camera to change the
  movement plane. Release to keep the position; Escape or focus loss cancels the drag.
  Handles include disabled lights and show through geometry. Directional lights have
  no position handle. Positions update the Rendering panel and preview live, including
  shadows and GI. New point and spot lights appear in front of the camera.
- Hold right mouse over the focused Scene view to look and fly with WASD/QE;
  Shift increases speed. Alt + left mouse orbits; middle mouse pans; wheel dollies.
  Scene-image drags retain navigation ownership when the panel is floating.
- The right-hand **Camera Settings** tab shows the Scene camera's **Position** and
  **Look at** point in normalized scene coordinates. Use **Copy camera pose** to
  share both as the `eye` and `target` arrays used in ZenApp camera paths. To
  restore a view in the same scene, paste each triple into its field and click
  **Apply view**. Open the tab from **View → Panels → Camera Settings** if hidden.
- **Camera Settings → Automatic speed** is on by default. With no saved view,
  the camera starts far enough back to fit the scene through the narrower
  viewport axis. Fly speed covers a quarter of the framed diagonal per second,
  slowing down when the eye gets closer to the orbit target. Imported models
  have a longest extent of one scene unit. A saved opening speed lasts until
  you frame something else. Run starts with the current speed.
- Press **F** to frame a selection for closer work or **Home** to frame the
  entire scene. **Rendering → View projection** selects perspective or
  orthographic projection. Shift triples fly speed.
- Turn off **Automatic speed** for a fixed speed of 0.001 to 100 scene units
  per second. **−/+** changes it by 0.01, or 0.1 with Ctrl. **Reset** restores
  the manual value of 1. Existing custom speeds stay in manual mode.
- The Scene toolbar's **Controls** checkbox shows a list of these mouse and keyboard
  controls over the bottom-left of the scene. The frame shortcuts come from the
  action registry. The setting is saved with the editor preferences, and the list
  is hidden when the view is too small to hold it.
- The render size, FPS, frame time and GPU memory appear at the top of the Scene
  viewer, beside its controls when space allows and wrapped below them in narrow panels.
- The orientation sphere in the top-right corner is bound to the camera. It shows
  world X (red), Y (green) and Z (blue) on a translucent ball whose great circles
  are brighter on the front half; faint rings mark the negative ends. Every camera
  change turns the sphere. Dragging the sphere orbits the camera around the current
  center at the same distance, so the sphere's surface follows the cursor (one
  sphere radius of drag turns the view one radian). Like the viewport orbit, pitch
  stops just short of straight up or down. Clicking an axis end without dragging
  views the scene from that side; straight-down and straight-up views keep X to the
  right. Left presses on the sphere never select the geometry behind it. Small
  views omit the sphere.
- Menus, toolbar buttons and shortcuts run the same registered actions, so each
  command has one label, shortcut and enabled state. Shortcuts work anywhere in the
  workspace except while typing, while a widget is active or while a menu or modal
  is open. Disabled commands explain which plan step enables them.
- Escape cancels navigation or a modal. Text input, active widgets, open popups,
  and loss of window/panel focus prevent viewport navigation.
- **Rendering** selects PBR or PBR + Global illumination, independently of the debug
  output. The editor starts in PBR + Global illumination; `--mode=pbr` starts in PBR. New/reset layouts select this panel in the right dock; existing layouts
  retain the `RenderSettings` identity. Inspector source values remain read-only.
- Output retains at most 2,048 entries of 4,096 characters each, with level/text
  filtering, Clear and Copy. Warnings and errors are colored, and the list follows
  new entries while it is scrolled to the bottom. Multi-line entries show one row per
  line. The filtered list is rebuilt only when the log, level or filter changes, and
  the horizontal scroll range covers the widest row shown since then. GPU memory and
  frame-time readings are snapshots.
- The status bar shows loading progress, or a failed load until its dialog is
  dismissed (hover for the error), the current selection and the rendering path
  actually drawn. It also notes resource changes that await Apply, a rendering
  settings error and a PBR fallback; hover for the reason. The Rendering footer
  reports the same status.

The frontend uses graphite surfaces, soft borders, blue accents and proportional
Roboto text. Only the focused panel's tab carries the blue accent, since shortcuts
and navigation follow focus; each tab has its own close button. The toolbar shows
icon buttons with Open labeled and the run controls centered. Tooltips name each
command and its shortcut, and say why a disabled command is unavailable. New and
reset layouts size the docks from preferred widths scaled by DPI; in small windows
each dock takes at most 35% of the space it splits. Input widths are capped and scale with DPI; toolbar controls
wrap. Rendering properties keep their labels in a left column and stack them above
their fields when panels become narrow; help text is muted, and warnings and
errors use amber and red. Camera Settings groups the Scene camera pose, fly speed,
and navigation shortcuts into cards. The Inspector keeps its read-only XYZ
fields and full-height dock. Save remains disabled in this viewer.

### Rendering configuration, lighting and diagnostics

On hardware with an RT pipeline, **Rendering → GI settings** starts in **Optimal** with
**Per-pixel diffuse**, temporal **ReSTIR GI** and **NRD REBLUR** when available.
Click **Apply** if changes are pending.

- Under **Ray sampling**, **Samples per pixel** offers **0.25 (Quarter)**, **0.5 (Half)**
  and **1 (Full)**. Full is the default for each enabled lobe. Half alternates checkerboard
  pixels. Quarter rotates through a 2×2 block. Changing rate resets history.
- **Ray sampling → Diffuse cache** reuses indirect light at ray hits, including those
  seen in reflections. Clear it and click **Apply** to isolate first-hit lighting.
  ZenApp exposes the same control under **F1 → GI settings → Ray sampling**.
- Under **ReSTIR GI**, **Enable sample reuse** lets indirect diffuse hits contribute across
  frames or nearby pixels. **History samples** limits temporal reuse. **Spatial reuse**
  starts off and can sample up to four neighbors.
- Under **Per-pixel denoiser**, **NRD REBLUR** filters both diffuse and reflection signals.
  For raw lighting, use **1 (Full)**,
  turn off **Enable sample reuse** and TAA, and set the denoiser to **Off**.

**Temporal anti-aliasing (TAA)** appears beside **Enable GI**. It starts off and can
be toggled independently of GI, ReSTIR and NRD. It jitters the raster camera and
accumulates final scene color. TAA pauses during diagnostic views and reference accumulation.
The GI startup defaults and
saved scene lighting are unchanged by the TAA switch.

**Rendering → Materials → Anisotropic
filtering** starts enabled for mipmapped raster textures, up to 16× within
device limits. These defaults complement the hardware-aware **Optimal** GI
preset. The scene target is 1920 × 1080 and scales to fit the dock. Compare
scene captures at native resolution when evaluating sharpness.

The Rendering panel owns an editable draft and an applied revision. Invalid edits
keep the applied preview intact. Light values, environment scalars, GI lighting controls
and output selection apply between frames. Resource changes such as shadow map resolution wait for **Apply**; other edits keep
previewing in the meantime. **Revert** discards whatever has not been applied.
**Apply** and **Revert** stay visible in a fixed bottom footer while settings scroll
above them. Live edits apply on the next frame, so the footer keeps reporting
"All changes applied" and both buttons stay disabled while a slider is dragged.
**Apply** is enabled while resource changes wait for it or a pending edit failed to
apply; **Revert** is enabled for either of those or a settings error. The panel
layout and scroll position stay stable during edits.
Section resets and **Reset setup** restore the session's defaults. GPU allocation
failures show a latched PBR fallback reason, with explicit retry and restoration of
the last successfully rendered setup.

Scenes start with their imported lights, including disabled ones. Zero-intensity
lights start at glTF's default intensity (1 cd or 1 lux) and black ones turn white.
Imported lights replace the environment light: such a scene starts with **Environment
lighting** off, while texture, intensity, rotation and skybox stay as previewed
(`imported_lights_replace_environment=false` in engine.cfg keeps both).
A scene without imported lights starts with none. Add point, directional or spot lights,
or six side/eight corner lights around the normalized bounds. Imported lights are
editable copies; **Reset imported lights** restores the file's rig, and **Clear
lights** is valid. New scenes reset the rig and environment lighting while retaining GI, the other
environment and output settings. The demo still opts into the six-light preset explicitly.

The **Light ball** in Rendering > Lighting is a movable point light for GI tests.
It draws a small sphere in the selected color and lights nearby surfaces in every
direction. Enable **Follow camera** to carry it ahead of the camera; disable it to
hold its world position while inspecting the result. Edit color, intensity, light
range, sphere radius, follow distance or the held position. Distances use the
normalized scene span of one: defaults are range 0.12, radius 0.005, follow distance
0.08 and intensity 0.0025. Range and follow distance must exceed the sphere radius.

Select **PBR + ray-traced GI** and enable the GI **Analytic lighting** contribution to
see bounce light. The ball casts six-face point-light shadows when mesh shadows
are enabled. Moving it updates visibility and invalidates affected lighting history. It has a separate lighting revision and uses none of the 32
scene-light slots. The sphere is a visual source indicator; the point light supplies
the energy, rather than adding an emissive mesh to the scene.

For a Sponza GI check, clear other lights and set environment intensity to zero,
enable the ball, and fly near a floor or wall. Hold it in place and compare
**Indirect intensity** at zero and one. The native test also provides an opt-in
Sponza capture: set `ZEN_EDITOR_LIGHT_BALL_SCENE` to the scene path and run
`EditorRenderingTest --gtest_also_run_disabled_tests --gtest_filter=*LightBallSponzaCapture*`
from the repository root. Images are saved under `build/rendering-validation`.
Light positions use the normalized rendering world; the setup records its source
center and scale.

**Mesh shadows** apply immediately in **PBR + ray-traced GI** and control shadows from
direct lights (including the light ball). They do not disable environment lighting
or occlusion along indirect rays. With no enabled shadow-casting lights, toggling this option
does not change the image; the result depends on the lights enabled under Lighting. To compare, add a
light under Lighting, keep its **Casts shadows** enabled and place an object between
the light and a visible surface. Environment lighting can soften the contrast;
temporarily lower its intensity to isolate the cast shadow. Only **Map size**
requires Apply. Shadow edits preflight the array size against reported GPU memory
before publication. The GI contribution switches affect indirect light,
separately from direct light, specular IBL and the
skybox. The panel reports resource errors.

**Debug output** provides final color, raw/linear depth, albedo, world normals,
shadow maps by light and point-light face, and raw and reconstructed GI.
Ranges and decoding run on the GPU. Selection bounds and light
markers are suppressed in diagnostics. Albedo/normals require the deferred path;
forward material scenes show an explicit unavailable reason and a cleared image.
Depth describes surfaces which write the scene depth target. Output resources are
built in the current graph and never cached as transient UI textures.

For repeatable captures, `--debug=final|depth|albedo|normal|shadow|gi-raw|gi-reconstructed`
selects an output and `--capture-scene=path.ppm --frames=N` captures the scene target
without workspace chrome. `--capture=path.ppm` still captures the full workspace.
Use `--smoke-test --frames=3` to wait for asynchronous loading before a short
capture run, without reaching the scripted navigation actions.
`--capture-graph=path.ppm --frames=N` opens the Render Graph window, counts frames
only after loading, and captures that window on the last frame. If that
presentation is declined, the request retries beyond the frame limit until
accepted or the existing consecutive-decline limit is reached; add
`--graph-select=PassName` to select and centre a pass first. Run it through a
renamed copy of the executable on machines with an RTSS overlay, as the test
runners do, or the overlay is drawn into the capture.

An accepted RDG capture also writes `path.ppm.passes.txt` next to that image.
This report uses the displayed layout, including its filters. It records the scene,
editor camera and extent, GI settings, frame, each pass's view and owning instance,
the resource version table and dependency edges. An empty feature path identifies
work outside a feature. The displayed total includes visible cards beyond the
current pan and zoom.

### Environment and skybox

The **Optimal** GI preset uses per-pixel diffuse with hardware ray queries and an RT pipeline. Devices without
these features use PBR. Editing a configuration control switches to **Custom**.
See [GI configuration](../Docs/HybridGI/GIConfiguration.md) for supported settings.
**Shadow method** selects shadow maps, ray tracing or ray tracing with visibility reuse.

The panel, `Data/engine.cfg` and ZenApp share one option list: each `gi_<name>` key is
ZenApp's `--gi-<name>` argument (`_` written as `-`), and `ZenApp --help` prints the list.
**Copy engine.cfg lines** and **Copy ZenApp arguments** copy the current values;
**Save as startup defaults** replaces the GI options in `Data/engine.cfg` and keeps its other lines.
The editor reads `Data/engine.cfg` at startup. ZenApp reads the settings saved in its `.zenrender`
setup, which records whether they are optimal; setups saved before this option keep their explicit
configuration. Pass `--gi-config=Data/engine.cfg` to use the editor's startup GI settings, or
`--gi-preset=optimal` to choose for the GPU. Options such as
`--gi-per-pixel-samples=0.5 --gi-denoiser=reblur` override the
setup. Use `gi_enabled=false` or `--gi-enabled=false` for PBR.

Set `ZEN_VULKAN_DEVICE` to a substring of an adapter name to select that GPU.


Open **Rendering → Environment** to select a skybox and image-based lighting
texture together. The repository includes the papermill cubemap. An optional
[starter set](../Data/Textures/Environments/README.md) of three outdoor skies and five
indoor HDRs (studio, rooms, corridor and workshop) from Poly Haven (CC0) is not
stored in the repository; `python Tools/fetch_environments.py` downloads it.
**Browse** accepts a 2:1 Radiance `.hdr` panorama up to 8K or a floating-point
RGBA16F/32F `.ktx`/`.dds` cubemap. A typed path is available when the window
backend has no native picker. **Refresh list** discovers additional
files under `Data/Textures`; browsing can load files elsewhere.

Intensity, rotation, environment lighting and skybox visibility apply immediately.
The override and controls persist across scene switches for this editor session;
they do not edit or save the glTF. **Scene / engine default** restores the selected
scene's authored image-based light when present, otherwise `environment_texture`
from engine configuration. A missing/unsupported file preserves the active texture
and reports an error. Open a scene with renderable geometry to enable these controls.

Use **Display exposure** to adjust brightness after lighting. Each additional EV
doubles the radiance entering the tone curve. **Display contrast** steepens the
curve around 18% display-linear gray. **Filmic tone mapping** gives deeper
shadows and a smooth highlight roll-off while keeping that gray point fixed.
These controls affect lit surfaces and the visible sky. They leave light
intensities and GI transport unchanged. Editing any of them resets the
display history used by TAA.

In a `.zenrender` setup, `rendering.exposureEV` accepts −8 to +8 and defaults to
0. `rendering.displayContrast` accepts 1 to 2 and defaults to 1.
`rendering.filmicToneMapping` defaults to `false` for the original Reinhard
curve. Start with indirect intensity at 1 and adjust exposure before changing
the balance of direct and indirect lighting.

**Rendering → Materials → Anisotropic filtering** requests up to 16× filtering
for trilinear material textures, especially useful on receding ground planes.
Set `rendering.anisotropicFiltering` to `true` to enable it in a setup. It defaults
to off to preserve authored filtering. The renderer keeps the original samplers
for ray queries, spatial atlases, streaming worlds and devices without enough
sampler slots.

Texture changes run between frames. HDR decoding/conversion runs on the CPU; upload,
irradiance generation, reflection prefiltering and drawing use the existing RDG/RHI
pipeline. Switching can briefly pause the editor while decoding and preparing GPU
resources. Retired environments cancel their queued preprocessing, and replacement
invalidates GI lighting history without rebuilding geometry or clearing selection.

For startup or capture runs, combine `--scene=...` with
`--environment=Environments/studio_small_09_1k.hdr` (after fetching the starter
set). Relative environment paths resolve under `Data/Textures`; absolute UTF-8
paths are also accepted.

Opening a scene shows a modal progress bar for reading data, preparing graphics
resources and publishing the scene. CPU import runs on an engine worker so the
window keeps repainting; GPU preparation and publication run on the engine thread,
after their operation has been displayed. While files are read, the bar shows
**processed files / total files × 100**, with the counts beside the percentage.
Each distinct model, external buffer and texture file counts once; embedded data
belongs to its containing file, and a cached `.zenasset` counts as one file. Before
dependency discovery establishes the total, after every file is processed, and during
graphics preparation and publication, the bar animates and names the current
operation instead of showing a percentage. Saving a cooked cache counts saved
resources. Failed loads keep the previous scene and show a
dismissible error. Startup scenes, File/Open and recent files use this same flow.

Assets lists the open scene's meshes, materials, textures and animations, with
category filters, search and grid/list views. Selecting one shows it in the
Inspector, including links to the materials, meshes and nodes that reference it.
Selecting a node or asset activates the Inspector's dock tab and reopens it if
closed, including clicking the already selected item. Clicking empty Scene space
clears selection and activates Rendering, reopening it if closed. Manual tab
changes remain in effect until the next selection change. The Inspector's permanent
Selection tab follows selection in Hierarchy, Scene and Assets. A reference link
from Selection opens a closable tab without changing the
scene selection. Further links navigate within that tab; Ctrl/Cmd-click opens or
focuses another tab. Each reference tab has Back/Forward buttons (Alt+Left/Right
while the Inspector is focused), including a route back to its originating page.
Switching pages retains their scroll and expanded sections. Selecting another
object returns to Selection while keeping reference tabs; loading another scene
clears those tabs. Tabs and history last for the current editor session.

Mesh assets, and the Mesh section of a selected node, show a material-free preview
like RenderDoc's mesh view. The mesh is drawn in its own vertex space, so node
transforms are not applied, from the open scene's GPU vertex and index buffers
into a separate image. Shading is Flat (face normals), Smooth (vertex normals) or
Normals (normals as colors); Wireframe overlays edges where the GPU supports line
fill. Drag to orbit, middle-drag to pan and use the wheel to zoom; **Frame** refits
the mesh bounds. The preview camera is independent of the Scene camera and refits
when another mesh is shown; shading options persist across selections. Only
triangle primitives are drawn, and the preview renders only in frames in which the
Inspector shows it.

Inspector Back/Forward buttons and shortcuts invoke the same registered actions.
Their shortcuts use an Inspector scope, so the workspace's global dispatcher cannot
trigger them from another panel. The frontend synchronizes navigation before drawing
its controls; `GetInspector()` only returns state, and successful scene replacement
resets navigation within the controller's load transaction.

Uncompressed RGBA8 textures show previews downsampled on the CPU to at most 128
pixels in their stored encoding,
so sRGB data is not decoded twice. Materials show that preview of their base color
texture tinted by the base color factor, or a swatch. Compressed and floating-point
textures show an icon. The loader's placeholder textures, its linear copies of
color images (folded into the original) and an unused default material are not
listed. Projects and a file browser for building scenes from several assets
belong to later plan steps.

The font is `Roboto-Medium.ttf` from the pinned ImGui dependency's `misc/fonts`
directory (Apache 2.0, attribution in upstream `docs/FONTS.md`). CMake supplies its
absolute location, including when using an offline ImGui checkout. The adapter's
default font remains the fallback. Editor styling does not change the runtime UI.

The ImGui layout lives in `imgui-layout-v2.ini`. Toolkit-independent preferences
(panel visibility, recent files and camera speed) live in
`preferences-v3.txt`, which the model layer reads and replaces atomically. The
directory is `%LOCALAPPDATA%/ZenEngine/ZenEditor` on Windows, or
`$XDG_CONFIG_HOME/ZenEngine/ZenEditor` (`~/.config/ZenEngine/ZenEditor` fallback).
Missing or invalid layouts are rebuilt. Without `preferences-v3.txt`, visibility and
recent files migrate from `preferences-v2.txt`, or visibility alone from
`preferences-v1.txt`; earlier files are left in place. Panels unknown to a saved file
use their default visibility, so adding or reordering panels is safe. Reset Layout
restores default visibility and keeps the recent files.
`--settings-dir=path` provides an isolated directory for testing.

Startup monitor scale controls the static font atlas and spacing; `--scale=1`,
`--scale=1.5`, or `--scale=2` provides a diagnostic override. Dock widths remain
adjustable; narrower panels wrap Inspector values. CJK/IME and rebuilding the
atlas while moving between monitors are follow-up work, as specified in the plan.

### Feature graph and RDG viewer

Click **Show RenderGraph** in the top toolbar or **View → Show RenderGraph** to
open a separate, resizable window. The toolbar uses an icon with a tooltip when
the full label would crowd Play/Pause/Stop. Further clicks focus the same window;
closing it leaves the editor and Play running.

**Feature graph** starts with the scene pipeline. For a first edit, select
**Skybox** under **Instances**, turn off **visible** and choose **Preview**.
The editor validates the draft and requests installation before the next frame
is recorded. The same renderer serves the scene and Play. An invalid draft stays
editable and the previous preview keeps running. Select **New → Scene pipeline**
and **Preview** to restore the default pipeline.

- **New → Empty with scene inputs** keeps the host bindings. Click or drag from the
  searchable library. Drag output pins onto inputs, or choose a compatible source
  under **Inputs**. Right-click an input to disconnect. Drag cards to move them,
  middle-drag to pan and use the wheel to zoom. **Fit** shows the entire graph.
- **Bypass** needs a replacement for every output. For a conditional bypass,
  choose a boolean input under **Enable when**. Mark requested outputs with
  **Result**. For a scene preview use **Presentation.color** as the only result.
  Each scene service may appear once and must feed presentation. Keep **Skybox**,
  **ToneMapping** and **Debug** on that path, including inside subgraphs.
  Use **Skybox → visible** to hide the background while retaining environment
  lighting. Disabling the writer itself could leave old pixels in the preview.
- **Make subgraph** wraps a native feature with its existing interface. Open it
  to change the shared definition, wire its **Group outputs**, or reuse it from
  the library. **Up** returns to the enclosing instance.
- Enter a path and **Save** to write a versioned `.zenpipeline` asset. Display
  names, notes, group labels, positions and zoom live in the separate
  `.zenpipeline.layout` file. **Load** opens a draft. **Browse** uses the native
  picker where available. **Watch** checks the saved
  or loaded file every half-second while the window is open. External edits trigger
  validation and preview. Local unsaved changes pause watching on conflict.
- **Show RDG passes** highlights captured work for the selected instance and
  its children. **Inactive in capture** means no pass was attributed to it.
  In **RDG passes**, select a pass and use **Edit feature** to navigate back to
  its originating instance. Editing the display name preserves these links.

#### RDG passes

The canvas flows from top to bottom, with dependencies pointing down and queue
lanes arranged side by side. It shows the compiled graph for a captured editor or
Play scene frame,
including host passes such as picking, bounds, UI and the Play compositor. Its
header identifies the scene, source, applied revision, frame, requested/effective
algorithm, and submission mode. Pending Apply edits are excluded. The staging
upload graph is excluded, and “accepted for submission” does not mean GPU completion.

Live captures update at most four times a second, including slider edits. **Freeze**
retains the captured graph even when changing scenes or starting Play; its original
source remains labeled and it is marked stale. **Refresh** requests the next
naturally rendered scene frame, including while frozen. Paused, hidden, or minimized
scene views keep the previous capture; Refresh never advances a paused scene.
If Freeze is enabled before a graph is available, the next successfully captured
scene frame fills the view once rendering resumes, then stays frozen. Failed
initial captures retry at the normal capture rate.

Use the wheel to zoom, middle/right drag to pan, and the minimap to navigate.
**Fit** rebuilds a compact layout and frames the graph; **Find pass** selects and
centres a matching pass at a readable zoom. Both ease into the new view over 150 ms.
Before manual navigation, auto-fit expands the view when new work outgrows it.
Removing temporary passes keeps the camera steady; Fit or resizing frames the
current graph again. Resizing after pan/zoom preserves zoom and the graph point
at the canvas centre.
Cards use queue colours, execution-order badges and host/async/culled chips.
Text stays at its baked font size: zoomed-out cards show shortened titles, then
colour blocks. Selecting or hovering a pass highlights its direct connections;
**View → Trace upstream and downstream** extends the highlight along the graph.
Only focused connections get resource labels; crowded labels are omitted and
their full reasons remain available on hover.

The inspector lists accesses, named formats and versions in a table. Hover a
resource for its full name and subresource details; click a dependency to select
and centre the other pass. **Culled passes** includes declared accesses
for passes the compiler removed. Selection and valid surviving pass positions are
preserved across conditional work by matching view, feature path, label, name,
type and occurrence. Passes move
when necessary to stay below their dependencies, and unused lanes consume no space.
Indistinguishable repeated names depend on occurrence order. An absent selection is
remembered until it returns.
Each pair of passes has one edge containing its resource and group-ordering reasons.
Full layouts use alternating ordering sweeps to reduce crossings and narrow
routing points to take long edges around intervening cards. Independent passes
wrap into rows of up to four cards per lane during Fit/full layout. Queue headers
stay pinned while panning. Cross-queue connections are dashed in the waiting
queue's colour. Faint frames group Hybrid/PerPixel/DiffuseCache/Shadow name prefixes.
**View → Hide host passes** hides UI, picking, bounds, mesh previews and scene
presentation; these remain in the capture. The **?** popup explains the legend.
At narrow widths the toolbar uses icons and moves Culled passes into **View**;
extra status details remain in chip tooltips. The popup honours `--scale`.

Geometry, labels and clipping use the existing ImGui → UIRenderer → VulkanRHI path
into the popup's own swapchain. The CPU prepares metadata and geometry; Vulkan
rasterizes the canvas. The window draws on changes, with one draw for each new
capture and settling frames after interaction. A visible idle popup does not prevent
the application from waiting for events when its scene windows are minimized.

## Boundaries for a future UI replacement

Each library has its own folder and include root, so a layer cannot include the
headers of a layer it does not link:

| Folder / target | Responsibility | Direct dependencies |
| --- | --- | --- |
| `Model/` `ZenEditorModel` | Scene parsing and the read-only `EditorScene` (node lookup, child lists, hierarchy filter, inspection, bounds), `SceneAssetIndex` and CPU previews, `EditorSelection` and pick stamps, `InspectorNavigation` tabs and history, `EditorCamera` and `ViewAxes` orientation math, the `EditorActions` registry, `EditorPreferences` and recent files, environment discovery, mesh preview settings, logs | `ZenCore` |
| `Rendering/` `ZenEditorRender` | `EditorViewport`: GPU scene publication as a prepare/commit/discard transaction, offscreen images, preview textures, selection bounds and GPU pick results. `MeshPreviewRenderer`: the Inspector's material-free mesh image. Reads the model, never changes it | `ZenEditorModel` |
| `Services/` `ZenEditorServices` | `EditorController`: owns the editor state, runs transactions across model and GPU (loading, applying picks, framing) and registers the core actions | `ZenEditorRender` |
| `Platform/` `ZenEditorPlatform` | Native title-bar hit testing, window actions, and macOS system menus; no ImGui types | `ZenEditorModel` |
| `ImGui/` `ZenEditorUI` | Workspace, descriptor-based panels (one file each under `Source/Panels`), theme palette, shortcut translation, toolkit layout file | Services, platform, `ZenImGui` |
| `App/` `zen_editor` | Application lifecycle, platform file picker, preference loading/saving, frame submission and diagnostics | `ZenEditorUI` |

A replacement frontend keeps the model, render and service libraries and their
tests; it draws `EditorController` state, dispatches its actions and replaces panels,
toolkit layout and input translation. It may supply neutral packets to `ZenUI` or use
its own renderer. Only `ZenEditorUI` and `zen_editor` link ImGui.

Adding a panel means one file under `ImGui/Source/Panels`, one factory call in
`CreateEditorPanels` and a descriptor with a stable ID and default dock area; the
default layout, View menu and saved visibility follow from the descriptor. Adding a
command means registering an action with the owner of the state it changes; menus,
toolbar and shortcuts then share it.

The application owns the device and its scene server. Initialize the device and
register shaders, then construct `RendererServer(device)` before initializing
`EditorController`. This setup also works without a native window.
`device.GetRendererServer()` returns a borrowed pointer while the server lives.
Release the controller first, then the server, then the device.

The offscreen `RenderView` contains borrowed color/depth images and physical extent.
`RendererServer::DispatchRenderWorkloads` requires this view explicitly and passes
it to scene graph builders. ZenApp supplies an offscreen scene view and composites
it into the native viewport before drawing its optional UI; paused frames reuse that
image. Other native clients can supply `RenderView::FromViewport(*nativeViewport)`, and the editor
supplies `EditorViewport::GetRenderView()`. Scene renderers retain neither a native viewport
nor an optional target override. The server's native viewport is used separately
for UI composition and presentation. `GetColorTarget()` and `GetDepthTarget()`
refer to either kind of target; there is no runtime/editor selection in the renderers.

The Scene panel renders a fixed 1920×1080 target and letterboxes it to the panel;
navigation/picks use that image rectangle. `EditorViewport::Resize` quantizes other
requested extents to eight pixels. Hidden/zero-size panels
skip scene rendering. The graph retains replaced images until queued work finishes;
ordinary splitter resize and GPU picking never introduce an idle wait. Model
replacement and native swapchain recreation use the existing synchronization path.

Color is single-sample SDR, stored encoded in an RGBA8 UNORM scene image and sampled
without another gamma conversion. UI uses the existing straight-alpha SDR policy.
HDR, linear-light UI blending and MSAA resolution are not provided by this viewer.

## Picking contract

Scene clicks retain the current selection and Inspector content until an R32_UINT
object-ID pass, one-pixel compute extraction and asynchronous buffer readback finish.
Only the completed visible-surface result updates selection; bounding-box candidates
are not published. A newer click supersedes an older in-flight result even if the
selection has not changed.

Queued requests must match the scene, camera, target and selection when their pass
is recorded. Recorded results survive later camera movement or viewport resizing,
but scene replacement or a newer selection still invalidates them. No ImGui object
or synchronous GPU wait is needed to apply a result. IDs map to scene-generation +
node-index identities, never display names.

The ID pass reuses scene geometry/transforms and material alpha-mask/backface rules.
It includes visible opaque and alpha-masked triangles. Blended or transmissive
surfaces, points and lines are excluded; a solid surface behind them may be selected.
Unselectable solid geometry occludes with ID zero. Background clicks clear selection.
Skinned/morphed geometry uses the loader's frozen initial pose. Instances use the
loader's expanded scene nodes; primitive-level, bone and per-vertex selection are
not implemented. Bounds are an x-ray line overlay. These are viewer policies, not a
claim of animated or transparency-aware precise selection.

## Verification and diagnostics

```powershell
cmake --build build/x64-windows-msvc-debug --target EditorModelTest EditorRenderingTest UIDrawPacketTest UIRenderingTest RuntimeLaunchTest WindowPlatformTest
ctest --test-dir build/x64-windows-msvc-debug -R "EditorModel|EditorRendering|UIDrawPacket|UIRendering|RuntimeLaunch|WindowPlatform" --output-on-failure
```

Model tests initialize no window, GPU or ImGui. Most rendering tests initialize no window
or ImGui; play-window tests create native windows. They exercise both RHI modes, including a CPU bounding-box hit that GPU
surface picking correctly clears, stale results, resize and scene replacement.
Neutral UI tests render a synthetic triangle and retire registered resources after
graph declaration. Runtime launch and native-window tests cover the standalone launch settings and fullscreen lifecycle.

`--smoke-test` runs 40 frames with resize, minimize/restore, hide/show, picks,
camera/projection changes, layout reset and asset selection. Combine it with `--rhi=inline` or
`--rhi=threaded`, `--mode=pbr|gi`, `--hidden`, and `--enable-validation` for native validation.
Validation defaults to on in Debug and off in Release and Performance. Use
`--enable-validation` or `--disable-validation` to override the default; conflicting
flags are rejected.
`--frames=N --capture=path.ppm` captures the last frame. Diagnostic capture waits
for completion; normal rendering does not use this capture path.

`EditorWindowChromeTest` verifies Windows client/drag/resize regions, decoration
restoration, maximize work-area bounds, double-click restore, and queued window
controls. The adapter follows the native
[custom-frame message protocol](https://learn.microsoft.com/en-us/windows/win32/dwm/customframe).
Windows 11's maximize-button hover Snap Layout menu is not implemented; the custom
button remains an ordinary UI control. Cross-monitor DPI transitions and manual
drag-to-snap behavior remain platform acceptance checks.

Validated on Windows with an AMD Radeon RX 7900 XT: Debug and Release builds,
the four build-option combinations, seven selected CTest suites, 29 swapchain
regression tests, native fixture/Sponza rendering, and synthetic 100%/150%/200% UI
scales. Restart/corrupt-layout recovery preserves neutral preferences; launching
from another directory and failed initial import recovery also pass. Actual per-monitor DPI changes, manual docking/navigation,
clipboard/IME, and other operating systems remain acceptance checks.
