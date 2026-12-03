#ifndef ZEN_LUMEN_PROBE_AO
#define ZEN_LUMEN_PROBE_AO
// Lumen's short-range AO (Doc/HybridGI/LumenProbeModePlan.md section 8), shared by its hardware-ray trace
// (lumen_probe_ao.rgen) and the pixel history that accumulates and applies it (lumen_probe_history.glsl).
// Include after lumen_probe.glsl.
// r.Lumen.ScreenProbeGather.ShortRangeAO.DownsampleFactor: one traced pixel per 2 x 2 pixels.
const int kLumenAODownsample = 2;
// The default LumenFinalGatherQuality traces 4 rays per traced pixel.
const uint kLumenAORays = 4u;
// r.Lumen.ScreenProbeGather.ShortRangeAO.MaxMultibounceAlbedo.
const float kLumenAOMaxMultibounceAlbedo = .5;
// Noise dimensions of the ray directions and of the upsampling pick (HybridSample).
const uint kLumenAORayDimension      = 0x5bd1e995u;
const uint kLumenAOUpsampleDimension = 0x27d4eb2fu;
ivec2      LumenAOExtent()
{
    return (ivec2(hybrid.resolution.xy) + kLumenAODownsample - 1) / kLumenAODownsample;
}
// The pixel a traced pixel stands for (GetDownsampledCoordJitter): a 4-rooks pattern over each 2 x 2 block of traced
// pixels that cycles with the frame, kept on screen.
ivec2 LumenAOJitter(ivec2 traced)
{
    uint index = (uint(traced.x & 1) + uint(traced.y & 1) * 2u + screenProbe.placement) % 4u;
    return ivec2((index & 2u) != 0u ? 1 : 0, (index & 1u) != 0u ? 0 : 1);
}
ivec2 LumenAOPixel(ivec2 traced)
{
    return min(traced * kLumenAODownsample + LumenAOJitter(traced), ivec2(hybrid.resolution.xy) - 1);
}
// Lumen's trace length, MaxScreenTraceFraction x 2 x GetScreenRayLengthMultiplierForProjectionType(depth).x, with
// MaxScreenTraceFraction = 2 probe tiles / the view width: the world size of two probe tiles (32 pixels) at the
// position's depth. The x row of the view projection scales view-space x to clip space; its length is 1 / tan(half the
// horizontal field of view), or 2 / the view width for an orthographic view, whose clip w is 1.
float LumenAOTraceDistance(vec3 position)
{
    vec4  clip = screenProbe.projectionView * vec4(position, 1);
    vec3  row  = vec3(screenProbe.projectionView[0][0], screenProbe.projectionView[1][0], screenProbe.projectionView[2][0]);
    float halfWidth              = clip.w / max(length(row), 1e-20);
    float maxScreenTraceFraction = 2.0 * float(screenProbe.spacing) / float(hybrid.resolution.x);
    return maxScreenTraceFraction * 2.0 * halfWidth;
}
// The bent normal as unorm 11/11/10 (PackRGB111110 of BentNormal * .5 + .5); its length is the AO.
uint LumenPackBentNormal(vec3 bentNormal)
{
    vec3 unorm = clamp(bentNormal * .5 + .5, 0.0, 1.0);
    return (uint(unorm.x * 2047.0 + .5) << 21) | (uint(unorm.y * 2047.0 + .5) << 10) | uint(unorm.z * 1023.0 + .5);
}
// Lumen's TShortRangeAO for filtering: the bent normal's direction and length, denoised separately.
vec4 LumenUnpackBentNormal(uint packed)
{
    vec3  bentNormal = vec3(packed >> 21, (packed >> 10) & 2047u, packed & 1023u) / vec3(2047, 2047, 1023) * 2.0 - 1.0;
    float len        = length(bentNormal);
    return vec4(bentNormal / max(len, 1e-4), len);
}
uint LumenPackAO(vec4 ao)
{
    return LumenPackBentNormal(normalize(ao.xyz + vec3(0, 0, 1e-6)) * ao.w);
}
// Lumen's InitShortRangeAO: unoccluded.
const vec4 kLumenUnoccluded = vec4(0, 0, 1, 1);
// Jimenez et al. 2016's multi-bounce AO (AOMultiBounce).
vec3 LumenAOMultiBounce(vec3 albedo, float ao)
{
    vec3 a = 2.0404 * albedo - .3324, b = -4.7951 * albedo + .6417, c = 2.7552 * albedo + .6903;
    return max(vec3(ao), ((ao * a + b) * ao + c) * ao);
}
float LumenConeConeIntersection(float arc0, float arc1, float angleBetween)
{
    float difference = abs(arc0 - arc1);
    return smoothstep(0.0, 1.0, 1.0 - clamp((angleBetween - difference) / (arc0 + arc1 - difference), 0.0, 1.0));
}
// Lumen's CalculateSpecularOcclusion: the reflection cone's overlap with the bent normal's visibility cone.
float LumenSpecularOcclusion(vec3 normal, float roughness, float ao, vec3 view, vec3 bentNormal)
{
    float reflectionCone  = max(roughness, .1) * HYBRID_PI;
    float unoccludedAngle = ao * HYBRID_PI;
    float angleBetween    = acos(clamp(dot(bentNormal, reflect(-view, normal)) / max(ao, .001), -1.0, 1.0));
    float occlusion       = LumenConeConeIntersection(reflectionCone, unoccludedAngle, angleBetween);
    // The bent normal's direction is unreliable close to full occlusion.
    return mix(0.0, occlusion, clamp((unoccludedAngle - .1) / .2, 0.0, 1.0));
}
#endif
