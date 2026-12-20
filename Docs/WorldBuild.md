# Build a world assembly

Use `Tools/build_world.py` to turn a layout into a version 2 manifest and build the scene with `zenassetc`. Run this example from the ZenEngine root with HarborWard beside the repository. The build writes into a new location outside ZenEngine and leaves the artist's layout untouched.

```powershell
build/venv/Scripts/python.exe Tools/build_world.py `
    --layout ../HarborWard/Art/layout.json --name HarborWard `
    --manifest ../HarborWard/Build/HarborWard.build.json `
    --output-dir ../HarborWard/Build/Cooked `
    --compiler build/x64-windows-msvc-release/bin/zenassetc.exe `
    --planning-budget 268435456 --import-workers 6
```

| Option | Effect |
|---|---|
| `--layout` | Read the authoritative model and placement list. |
| `--manifest` | Atomically write the generated JSON manifest. |
| `--name` | Use a simple ASCII name for the output assembly. |
| `--output-dir` | Place the assembly and model packages here. The manifest stores a relative path. |
| `--compiler` | Set the path to the standard asset compiler. |
| `--planning-budget` | Override the planning allowance in bytes. Omit to keep the compiler default. |
| `--import-workers` | Set the number of importer threads per model from 1 to 64. |
| `--manifest-only` | Generate a manifest without a compiler or a build report. |
| `--assembly-only` | Rebuild placements from a previous assembly without checking source freshness. Use only for placement edits. |
| `--cell-size` | Enable the optional spatial build-and-test index with a positive finite grid size in meters. |
| `--grid-origin` | Set the world XZ grid origin in meters as two finite numbers. Defaults to `0 0`. |
| `--persistent` | Repeatable placement key to place in the separate persistent collection instead of a grid cell. |

## Authoritative Layout JSON

```json
{
  "models": [
    {"key": "dock", "source": "models/dock.gltf"}
  ],
  "instances": [
    {
      "key": "dock-01",
      "model": "dock",
      "transform": [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1],
      "submitLights": true
    }
  ]
}
```

- Keys in `models` and `instances` must be unique within their collection and match `^[A-Za-z0-9_-]{1,128}$`.
- `source` paths are resolved relative to the layout file's parent directory and must stay inside it.
- Each `transform` contains 16 finite numbers in column-major order and must represent an affine transform. The optional `submitLights` flag defaults to true.
- Unknown or duplicate JSON fields fail validation before the tool writes any files.

## Output and verification

Each model gets one desktop job with vertex-fetch optimization, unquantized positions, mipmaps, lossless texture storage, Zstandard level 3 and meshoptimizer. A repeated placement shares the same model. Keep the `.zenscene` and its `models/` directory together.

The tool runs `zenassetc validate`, then compares the cooked placements and model revisions with the layout and build results using `inspect --build-info on`. An unchanged build can reuse all packages without republishing the assembly.

The tool replaces `HarborWard.build.report.json` beside the manifest only after the checks succeed. The report includes machine-local input paths and hashes. Keep this report in the build workspace. Matching image checksums, codecs, encodings and byte counts identify possible duplicates across jobs. This comparison alone cannot establish GPU memory savings.

## Optional spatial build-and-test index

Pass `--cell-size` to emit a deterministic compact JSON index at `<output-dir>/<name>.cells.json` after assembly verification completes. The build tools use this development index alongside the current assembly. It links the relative assembly filename and package identity without duplicating transform tables or recording machine-local paths.

```powershell
build/venv/Scripts/python.exe Tools/build_world.py `
    --layout ../HarborWard/Art/layout.json --name HarborWard `
    --manifest ../HarborWard/Build/HarborWard.build.json `
    --output-dir ../HarborWard/Build/Cooked `
    --compiler build/x64-windows-msvc-release/bin/zenassetc.exe `
    --planning-budget 268435456 --import-workers 6 `
    --cell-size 120 --grid-origin -240 -240 --persistent inst_horizon
```

- Each non-persistent placement belongs to exactly one cell by its world XZ translation using floor division on half-open cells, including negative coordinates.
- Each leaf cell records its grid coordinates, stable ID, nominal world-space XZ rectangle, conservative 3D content bounds from all eight transformed model corners, referenced model keys and placement keys.
- Placements named with `--persistent` are kept in a separate persistent collection with their own model list and union bounds, and unknown keys fail validation.
- Occupied leaf cells are grouped into single-level 2x2 parent groups with stable IDs, explicit child coverage, union bounds and a `null` proxy field reserved for future HLOD work.
- `--manifest-only` skips index generation and leaves manifest-only output unchanged.

## Regional cook mode

For worlds that exceed a single compiler planning budget, use `Tools/build_regions.py` to partition the same authoritative layout into regional chunks, cook each chunk with `zenassetc`, publish read-only content-addressed chunk snapshots, and emit `<name>.regions.json`.

```powershell
build/venv/Scripts/python.exe Tools/build_regions.py `
    --layout ../HarborWard/Art/layout.json --name HarborWard `
    --output-dir ../HarborWard/Build/Regions `
    --work-dir ../HarborWard/Build/Work `
    --compiler build/x64-windows-msvc-release/bin/zenassetc.exe `
    --cell-size 120 --grid-origin -240 -240 --region-cells 2 --max-models 10 `
    --persistent inst_horizon --import-workers 6
```

| Option | Effect |
|---|---|
| `--layout` | Read the authoritative model and placement list. |
| `--name` | Simple ASCII world name (produces `<name>.regions.json` in `--output-dir`). |
| `--output-dir` | Dedicated cooked output directory for chunk assemblies, immutable snapshots, shared `models/`, and `<name>.regions.json`. |
| `--work-dir` | Separate workspace directory for mutable per-chunk `.build.json` manifests and `.build.report.json` reports. |
| `--compiler` | Path to the standard `zenassetc` executable. |
| `--cell-size` | Positive finite grid cell size in meters. |
| `--grid-origin` | Optional world XZ grid origin in meters as two finite numbers. Defaults to `0 0`. |
| `--persistent` | Repeatable placement key assigned to the persistent collection. |
| `--region-cells` | Number of cells per region edge (`N` for `NxN` regions, defaults to `2`). |
| `--max-models` | Maximum models per cooked chunk (defaults to `10`). |
| `--planning-budget` | Optional per-chunk planning budget in bytes. Omit to keep the compiler default. |
| `--import-workers` | Optional importer thread count per model from `1` to `64`. |

### Ownership and publication

The region assignment uses the same binary32 transforms as the stored assembly. Cells and regions include their lower edges and exclude their upper edges, including at negative coordinates. A model used across multiple regions gets a single shared job. A model used only by persistent placements gets a persistent job. Unused models cause a build error.

Within each group, the builder sorts logical model keys and creates batches of at most `--max-models` models. All placements of a model stay with that job. The work directory holds generated manifests and reports. The dedicated output directory holds mutable assemblies for reuse, read-only copies named by SHA-256 and shared packages under `models/`.

The builder validates each snapshot and its packages before atomically replacing `<name>.regions.json`. The index names immutable revisions and records spatial coverage. If a later region fails, newly created snapshots can remain on disk and the last published index still resolves its original packages. Keep all referenced files together. This index is build data for development. ZenApp can open the full `.zenscene` or a native world index built from it.

### Publish a native world from a complete assembly

Work beside the cooked assembly so that each cell can use the existing relative model paths. For the 480 m Harbor Ward district run

```powershell
zenassetc partition HarborWard.zenscene HarborWard.zenworld --cell-size 120 --grid-origin -240 -240 --persistent inst_horizon
zenassetc inspect HarborWard.zenworld --build-info on
zenassetc validate HarborWard.zenworld
```

Use `--world-origin X Y Z` to place the entire district in a double-precision world frame. Grid coordinates stay relative to that point. Each `--persistent` argument names one placement. The compiler verifies model payloads and publishes revisioned assemblies before replacing the index. Retain older cell and model revisions while a reader may still reference them. The output is independent of the development region reports.

### Runtime activation

Set `packagePath` in a copy of the regular `.zenrender` setup to the native world index. Keep the authored normalization center, scale, camera and lights. All grid and gameplay distances use meters. The setup eye and path use the same render units as the full assembly. A world origin offsets the entire district including the observer.

The render origin follows the camera in 1,024 m steps by default. Use `--world-rebase-m=120` to exercise multiple shifts in Harbor Ward or `--world-rebase-m=0` to keep the origin fixed. A shift happens when any axis exceeds three quarters of the step. The dead band prevents rapid switches on a short reversal. Check `origin_revision` and the three origin coordinates on each `world_frame` line. The grid and the persistent actor store stay in absolute meters.

A host tracking a distant camera can call `RenderScene::SetWorldEye` with its double-precision absolute position before each update. The camera continues to supply the lens and orientation. After an origin change, draw transforms, positional lights and voxel bounds share the new frame. GI restarts its temporal history. Author lights and camera paths in the original setup frame. Supply direct edits to render instance matrices in the current render frame.

The Harbor Ward travel test uses `--world-preload-m=240 --world-radius-m=145 --world-hysteresis-m=30`. The preload distance determines which render slots are prepared at startup. The smaller radius controls CPU activation and near-field lighting coverage. Visibility can extend that distance, and the unload margin prevents churn. `world_frame` profile entries separate active reader charges, read counts, thread handoff, native acceptance and frames using already prepared geometry while a read catches up. Inspect GPU allocation categories separately.

New cells can place more instances of a startup model and admit additional static triangle models from their validated packages. Startup mesh and image storage stays pinned. When the initial set is incomplete, the renderer reserves up to 128 MiB for new model vertices, indices and UVs. Detail pages use their own ranges. The loader can reuse compatible startup images after verifying their backing data. New unique images enter at full detail. Use the active scene's UV stride as the limit for incoming models.

For a scripted path, add `--world-prefetch-frames=12` to include a future camera frustum. Leave it at zero for unannounced cuts. For interactive use, call `RenderScene::PrefetchWorldView` before the next view update. This extra view lasts for one update. Repeat the request while the move is pending. A cut into missing content can still expose a gap before a cold load finishes.

Compare `uploaded_models` and `released_models` with `model_pool_bytes`, `model_used_bytes` and `model_retiring_bytes` in the frame log. The first byte count is a reservation. The latter two track active ranges and pending GPU retirement within that reservation. They exclude images and acceleration structures.

Runtime gameplay hosts can access `LoadedScene::Actors()` for worlds. Travel checks static triangle support and vertical clearance for a square footprint before accepting a player move. Animated geometry requires a collision proxy.
