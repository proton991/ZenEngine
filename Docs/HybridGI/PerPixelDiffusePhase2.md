# Phase 2 review · Single-bounce diffuse

**Proceed to receiver reconstruction.** The raw signal has high variance. Its measured changes have little correlation at distances of 4–16 pixels, and removing the reflection cache preserved the diffuse samples exactly. The shaded shop is still too dark and the sunlit foliage is too bright. This phase does not establish final image quality.

## Transport and integration

The receiver keeps one cosine draw and separate compact sky visibility. The [hit shader](../../ZenRender/Shaders/VoxelGI/diffuse_hit_lighting.glsl) evaluates emission once, accounts for unshadowed analytic lights and selects at most one shadowed connection per diffuse hit. Delta lights and compact sky sources enter as discrete contributions. The residual sky uses a cosine and environment mixture with the combined density. [Selection](../../ZenRender/Shaders/VoxelGI/diffuse_connection.glsl) weights candidates by luminance and divides by the probability of picking the winning connection. Transmission can continue to another surface. The single-bounce measurement has no higher-order diffuse lookup.

- The [GPU energy check](../../build/per-pixel-diffuse/phase2-impl/energy.log) exercises the cosine PDF, split versus unsplit uniform sky, blocked light, emission, colored visibility and material response. The [pass-list check](../../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl) checks the lack of diffuse dependencies on world resolution. Both passed in four execution modes. [Shader reflection](../../build/per-pixel-diffuse/phase2-impl/shader-reflection.log) and [SPIR-V validation](../../build/per-pixel-diffuse/phase2-impl/spirv-val.log) passed.
- The [controlled run](../../build/per-pixel-diffuse/phase2-result/pt/zen.run.json) and [zero-cache run](../../build/per-pixel-diffuse/phase2-result/zero/zen.run.json) differ in specular GI. Capacity went from 262,144 entries to zero. [Both crops](../../build/per-pixel-diffuse/phase2-result/zero/cache-independence.json) matched bit for bit for raw sky, bounce, material-applied diffuse, trial validity, receiver data, motion and coverage over 984,699 trials. This exercises deliberate disablement. It does not simulate allocation failure.

## RTXGI check

Zen's secondary emissive switch leaves lamps visible on primary surfaces. The RTXGI tracer disables emission at every vertex. For the controlled run, [prepare_reference.py](../../build/per-pixel-diffuse/prepare_reference.py) made a separate desktop package with the ten emitting materials set to zero emission. [Resource checksums](../../build/per-pixel-diffuse/matched/resources.json) matched for every mesh and texture. The other differences were the ten material records, source document and build metadata. The 1216 × 416 control crop had zero lit primary emission at both poses. The original setup and assets remain unchanged.

The reference is accumulated **total color** at 1,024 spp with eight path vertices and jitter. Zen uses one fresh diffuse trial with TAA off. Both use the same model, 1920 × 1080 poses, uniform environment, directional light and exposure for viewing. Camera centers agreed within 0.000004 model units after reversing normalization. The reference 256-sample subset differed in mean by less than 0.01% at each pose. These measurements include differences in material response, path depth and antialiasing. They cannot isolate diffuse bias.

| Scene-linear luminance | Pose 7 | Pose 8 |
|---|---:|---:|
| RTXGI mean | 0.068467 | 0.068476 |
| Zen mean | 0.068913 | 0.068993 |
| Relative difference | +0.65% | +0.76% |
| Road shadow step, RTXGI | 0.08653 | 0.08636 |
| Road shadow step, Zen | 0.09349 | 0.09190 |

[Region measurements](../../build/per-pixel-diffuse/phase2-result/pt/metrics.json) use rectangles selected on [RTXGI pose 7](../../build/per-pixel-diffuse/pt7.png) before inspecting the candidate. In [Zen pose 7](../../build/per-pixel-diffuse/phase2-result/pt/zen-7.png), the bakery measured 0.02263 against 0.02677, the grilles 0.03080 against 0.03244, paving 0.05483 against 0.04829 and foliage 0.02338 against 0.01400. The shadow step measures mean light minus shade on either side of the diagonal road shadow over 50 rows.

## Advancing café walk

The [walk](../../build/per-pixel-diffuse/phase2-result/walk/zen.run.json) uses the original HDR setup with emitting materials, 2240 × 1260, rows 410–857, frames 10–12 and sample indices 13–15. All runs used Release ZenApp on the RTX 5080, threaded recording, async compute disabled, validation on and TAA off. No reference images were used to select receivers.

| Signed display change | Samples | RMS in display levels | Ten-level reversals |
|---|---:|---:|---:|
| Pixel | 1,235,058 | 56.31 | 175,378 / 526,437 |
| 8 × 8 | 13,479 | 7.78 | 417 / 5,822 |
| 16 × 16 | 2,933 | 4.28 | 9 / 1,192 |

[Tracked measurements](../../build/per-pixel-diffuse/phase2-result/walk/motion-10.json) use full receiver coverage, positive diffuse trials and compatible identity, geometric normal and depth on every contributing bilinear tap. A block requires 75% support. There were 1,636 and 1,527 newly visible pixels on the two steps. [Spatial correlations](../../build/per-pixel-diffuse/phase2-result/walk/correlation.json) of signed diffuse changes on compatible surfaces stayed below 0.006 in magnitude at 4, 8 and 16 pixels. This short sample cannot establish playback stability.

Local evidence includes the [run script](../../build/per-pixel-diffuse/review_phase2.py), [analysis](../../build/per-pixel-diffuse/validate.py), [archived data](../../build/per-pixel-diffuse/phase2-result/walk/archive.json) and [raw view](../../build/per-pixel-diffuse/phase2-result/walk/diffuse-11.png). The phase-specific manifests preserve the executable, shader and input hashes.
