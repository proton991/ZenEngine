#define DENOISE_GUIDE_ONLY
#include "gi_denoise_common.glsl"
#include "gi_common.glsl"
#include "screen_probe.glsl"
#ifdef SCREEN_PROBE_HISTORY_SOURCES
// The environment's compact sources are exact per pixel (screen_probe_sources.comp). Resampling them
// with the history would blur their hard shadow edges during motion and widen the clamp's neighbourhood
// variance enough to keep the blur. ScreenProbeGather leaves inputSky residual when this pass runs;
// outputSky stores the filtered residual history and outputLitSky adds the current sources for lighting.
#    define SCREEN_PROBE_DIFFUSE_ONLY
#    include "screen_probe_source_gather.glsl"
#endif

#include "screen_probe_pixel_guide.glsl"
layout(set = 1, binding = 134) uniform sampler2D inputSky;
layout(set = 1, binding = 135) uniform sampler2D inputBounce;
layout(set = 1, binding = 136) uniform sampler2D previousSky;
layout(set = 1, binding = 137) uniform sampler2D previousBounce;
layout(set = 1, binding = 138, rgba16f) writeonly uniform image2D outputSky;
layout(set = 1, binding = 139, rgba16f) writeonly uniform image2D outputBounce;
layout(set = 1, binding = 161) uniform sampler2D probeNoise;
layout(set = 1, binding = 141, rgba32ui) writeonly uniform uimage2D outputGuide;
#ifdef SCREEN_PROBE_HISTORY_SOURCES
layout(set = 1, binding = 142, rgba16f) writeonly uniform image2D outputLitSky;
#endif
layout(std430, set = 1, binding = 181) buffer ScreenProbeSpecTileArgs
{
    uvec4 specTileArgs[2];
};
layout(std430, set = 1, binding = 182) writeonly buffer ScreenProbeSpecRoughTiles
{
    uint specRoughTiles[];
};
layout(std430, set = 1, binding = 183) writeonly buffer ScreenProbeSpecGlossyTiles
{
    uint specGlossyTiles[];
};

// 8x8 tiles (2 warps) with compact 592 B SMEM (768 B aligned): fits 10+ CTAs/SM even inside an
// 8 KB Blackwell SMEM carveout so ScreenProbeHistory is completely immune to carveout cliff spikes.
layout(local_size_x = 8, local_size_y = 8) in;
// Lumen's screen-space temporal filter keeps at most ten frames (MaxFramesAccumulated), whatever changed.
const float kPixelHistoryLimit = 10.0;
const int   kTileWidth         = 8;
const int   kVarianceRadius    = 2;
const int   kNeighborhoodWidth = kTileWidth + 2 * kVarianceRadius;
const int   kHistoryLanes      = kTileWidth * kTileWidth;
shared uint gatherLuminance[kNeighborhoodWidth * kNeighborhoodWidth]; // packHalf2x16(skyLuma, bounceLuma) = 576 B
shared uint warpNeedsVariance[8];                                     // 32 B (bit 0: variance, bit 1: glossy tile)

bool PixelHistoryInView(ivec2 p, ivec2 extent)
{
    return all(greaterThanEqual(p, ivec2(0))) && all(lessThan(p, extent));
}

struct PrevPosReconstructor
{
    vec4 baseClip;
    vec4 stepX;
    vec4 stepY;
    vec4 colZ;
};

PrevPosReconstructor MakePrevPosReconstructor(ivec2 base, ivec2 extent)
{
    vec2 invExtent = 1.0 / vec2(extent);
    vec2 ndcBase   = (vec2(base) + 0.5) * invExtent * 2.0 - 1.0;
    mat4 invVP     = pixelHistory.previousInverseViewProjection;
    vec4 baseClip  = invVP * vec4(ndcBase, 0.0, 1.0);
    vec4 stepX     = invVP[0] * (2.0 * invExtent.x);
    vec4 stepY     = invVP[1] * (2.0 * invExtent.y);
    return PrevPosReconstructor(baseClip, stepX, stepY, invVP[2]);
}

bool PixelHistoryTapValidFast(ivec2                p,
                              ivec2                offset,
                              ivec2                extent,
                              GIDenoiseGuide       guide,
                              uint                 currentNormals,
                              float                planeLimit,
                              PrevPosReconstructor recon)
{
    bool valid = false;
    if (PixelHistoryInView(p, extent))
    {
        uvec3 g = texelFetch(previousGuide, p, 0).xyz;
        if (g.z == guide.identity)
        {
            bool  sameNorm = g.y == currentNormals;
            float normDot  = 1.0;
            float geomDot  = 1.0;
            vec3  oldGeom  = guide.geometric;
            if (!sameNorm)
            {
                vec4 normals   = unpackUnorm4x8(g.y);
                vec3 oldNormal = DecodeGBufferNormal(normals.xy);
                normDot        = dot(guide.normal, oldNormal);
                if (normDot >= 0.9)
                {
                    oldGeom = DecodeGBufferNormal(normals.zw);
                    geomDot = dot(guide.geometric, oldGeom);
                }
            }
            if (normDot >= 0.9 && geomDot >= 0.9)
            {
                float depth       = uintBitsToFloat(g.x);
                vec4  clip        = recon.baseClip + float(offset.x) * recon.stepX + float(offset.y) * recon.stepY + depth * recon.colZ;
                vec3  oldPosition = clip.xyz / clip.w + pixelHistory.previousWorldOrigin.xyz;
                vec3  delta       = oldPosition - guide.position;
                float planeErr    = sameNorm ? abs(dot(delta, guide.geometric))
                                             : max(abs(dot(delta, guide.geometric)), abs(dot(delta, oldGeom)));
                valid             = planeErr <= planeLimit;
            }
        }
    }
    return valid;
}

// 5-tap Jimenez bilinear Catmull-Rom: algebraically identical to the 12-tap corner-less
// Catmull-Rom kernel while issuing only 5 hardware bilinear textureLod() fetches instead of 12 texelFetch().
vec4 PixelHistoryCubic5TapRaw(sampler2D history, ivec2 base, vec2 fraction, vec2 invExtent)
{
    vec4  wx     = CatmullRomWeights(fraction.x);
    vec4  wy     = CatmullRomWeights(fraction.y);
    float w12x   = wx[1] + wx[2];
    float w12y   = wy[1] + wy[2];
    float u0     = (float(base.x) - 0.5) * invExtent.x;
    float u12    = (float(base.x) + 0.5 + wx[2] / w12x) * invExtent.x;
    float u3     = (float(base.x) + 2.5) * invExtent.x;
    float v0     = (float(base.y) - 0.5) * invExtent.y;
    float v12    = (float(base.y) + 0.5 + wy[2] / w12y) * invExtent.y;
    float v3     = (float(base.y) + 2.5) * invExtent.y;

    float wTop    = w12x * wy[0];
    float wLeft   = wx[0] * w12y;
    float wCenter = w12x * w12y;
    float wRight  = wx[3] * w12y;
    float wBottom = w12x * wy[3];

    vec4 sum = wTop * textureLod(history, vec2(u12, v0), 0.0)
             + wLeft * textureLod(history, vec2(u0, v12), 0.0)
             + wCenter * textureLod(history, vec2(u12, v12), 0.0)
             + wRight * textureLod(history, vec2(u3, v12), 0.0)
             + wBottom * textureLod(history, vec2(u12, v3), 0.0);
    float weight = wTop + wLeft + wCenter + wRight + wBottom;
    return sum / max(weight, 1e-20);
}

vec4 PixelHistoryCubic5Tap(sampler2D history, ivec2 base, vec2 fraction, vec2 invExtent)
{
    return max(PixelHistoryCubic5TapRaw(history, base, fraction, invExtent), vec4(0));
}

void LoadPixelHistory(ivec2                   pixel,
                      ivec2                   extent,
                      GIDenoiseGuide          guide,
                      PackedProbeHistoryGuide currentGuide,
                      out vec4                sky,
                      out vec4                bounce)
{
    sky             = vec4(0);
    bounce          = vec4(0);
    bool stationary = hybrid.resolution.w != 0u;
    vec2 previousPixel;
    if (!ReprojectProbePixel(pixel, guide.position, extent, previousPixel))
    {
        return;
    }
    ivec2 base     = ivec2(floor(previousPixel));
    vec2  fraction = fract(previousPixel);
    if (stationary)
    {
        if (PixelHistoryInView(base, extent))
        {
            uvec3 g     = texelFetch(previousGuide, base, 0).xyz;
            bool  valid = g.z == guide.identity && g.y == currentGuide.normals && g.x == currentGuide.depth;
            if (!valid && g.z == guide.identity)
            {
                PrevPosReconstructor recon = MakePrevPosReconstructor(base, extent);
                valid = PixelHistoryTapValidFast(base, ivec2(0), extent, guide, currentGuide.normals,
                                                 DenoisePlaneLimit(guide.position), recon);
            }
            if (valid)
            {
                sky    = texelFetch(previousSky, base, 0);
                bounce = texelFetch(previousBounce, base, 0);
            }
        }
        return;
    }

    float                planeLimit = DenoisePlaneLimit(guide.position);
    PrevPosReconstructor recon      = MakePrevPosReconstructor(base, extent);
    uint                 validMask  = 0u;
    float                support    = 0.0;
    vec2                 tapMoment  = vec2(0);
    for (int tap = 0; tap < 4; ++tap)
    {
        ivec2 offset = ivec2(tap & 1, tap >> 1);
        ivec2 p      = base + offset;
        if (PixelHistoryTapValidFast(p, offset, extent, guide, currentGuide.normals, planeLimit, recon))
        {
            validMask    |= 1u << uint(tap);
            vec2  axes    = mix(1.0 - fraction, fraction, vec2(offset));
            float weight  = axes.x * axes.y;
            support      += weight;
            tapMoment    += weight * vec2(offset);
        }
    }

    bool diffCubicValid = validMask == 0xfu;
    if (diffCubicValid)
    {
        const ivec2 outer[8] =
            ivec2[8](ivec2(-1, 0), ivec2(-1, 1), ivec2(2, 0), ivec2(2, 1), ivec2(0, -1), ivec2(1, -1), ivec2(0, 2), ivec2(1, 2));
        for (int tap = 0; tap < 8; ++tap)
        {
            ivec2 off = outer[tap];
            if (!PixelHistoryTapValidFast(base + off, off, extent, guide, currentGuide.normals, planeLimit, recon))
            {
                diffCubicValid = false;
                break;
            }
        }
    }

    vec2 invExtent = 1.0 / vec2(extent);
    if (diffCubicValid)
    {
        sky    = PixelHistoryCubic5Tap(previousSky, base, fraction, invExtent);
        bounce = PixelHistoryCubic5Tap(previousBounce, base, fraction, invExtent);
    }
    else if (support >= .25)
    {
        for (int tap = 0; tap < 4; ++tap)
        {
            if ((validMask & (1u << uint(tap))) != 0u)
            {
                ivec2 offset = ivec2(tap & 1, tap >> 1);
                vec2  axes   = mix(1.0 - fraction, fraction, vec2(offset));
                float weight = axes.x * axes.y;
                if (weight > 0.0)
                {
                    ivec2 p  = base + offset;
                    sky     += weight * texelFetch(previousSky, p, 0);
                    bounce  += weight * texelFetch(previousBounce, p, 0);
                }
            }
        }
        sky    /= support;
        bounce /= support;
        vec2  shift    = tapMoment / support - fraction;
        bool  alongX   = abs(shift.x) > abs(shift.y);
        float distance = alongX ? shift.x : shift.y;
        if (abs(distance) > .01)
        {
            ivec2 nearOff = ivec2(round(tapMoment / support));
            ivec2 farOff  = nearOff + (alongX ? ivec2(int(sign(distance)), 0) : ivec2(0, int(sign(distance))));
            if (PixelHistoryTapValidFast(base + nearOff, nearOff, extent, guide, currentGuide.normals, planeLimit, recon)
                && PixelHistoryTapValidFast(base + farOff, farOff, extent, guide, currentGuide.normals, planeLimit, recon))
            {
                vec3 slope = texelFetch(previousBounce, base + farOff, 0).rgb - texelFetch(previousBounce, base + nearOff, 0).rgb;
                bounce.rgb = max(bounce.rgb - abs(distance) * slope, vec3(0));
            }
        }
        sky.w    = min(sky.w, support);
        bounce.w = min(bounce.w, support);
    }
}

void LoadGatherLuminance(ivec2 extent, ivec2 local, vec2 current)
{
    ivec2 origin = ivec2(gl_WorkGroupID.xy) * kTileWidth;
    gatherLuminance[(local.y + kVarianceRadius) * kNeighborhoodWidth + local.x + kVarianceRadius] = packHalf2x16(current);
    for (int i = int(gl_LocalInvocationIndex); i < kNeighborhoodWidth * kNeighborhoodWidth; i += kHistoryLanes)
    {
        ivec2 offset = ivec2(i % kNeighborhoodWidth, i / kNeighborhoodWidth) - kVarianceRadius;
        if (!PixelHistoryInView(offset, ivec2(kTileWidth)))
        {
            ivec2 p = clamp(origin + offset, ivec2(0), extent - 1);
            vec2  l = vec2(HybridLuminance(texelFetch(inputSky, p, 0).rgb), HybridLuminance(texelFetch(inputBounce, p, 0).rgb));
            gatherLuminance[i] = packHalf2x16(l);
        }
    }
    barrier();
}

vec2 GatherVariance(ivec2 local)
{
    vec4 moments = vec4(0);
    for (int y = 0; y <= 2 * kVarianceRadius; ++y)
    {
        int row = (local.y + y) * kNeighborhoodWidth + local.x;
        for (int x = 0; x <= 2 * kVarianceRadius; ++x)
        {
            vec2 l   = unpackHalf2x16(gatherLuminance[row + x]);
            moments += vec4(l, l * l);
        }
    }
    moments /= 25.0;
    return max(moments.zw - moments.xy * moments.xy, vec2(0));
}

vec3 ClampPixelHistory(vec3 history, vec3 current, float difference, float tolerance)
{
    float excess   = max(difference - tolerance, 0.0);
    float pullback = excess / max(difference, 1e-20);
    return mix(history, current, pullback * pullback);
}

void main()
{
    ivec2                   pixel           = ivec2(gl_GlobalInvocationID.xy);
    ivec2                   extent          = imageSize(outputSky);
    bool                    inView          = PixelHistoryInView(pixel, extent);
    ivec2                   p               = min(pixel, extent - 1);
    vec4                    gatheredSky     = texelFetch(inputSky, p, 0);
    vec3                    sky             = gatheredSky.rgb;
    float                   sampleMass      = gatheredSky.w;
    vec4                    gatheredBounce  = texelFetch(inputBounce, p, 0);
    vec3                    bounce          = gatheredBounce.rgb;
    vec2                    age             = vec2(0);
    PackedProbeHistoryGuide packed          = PackedProbeHistoryGuide(0u, 0u, 0u);
    vec4                    oldSky = vec4(0), oldBounce = vec4(0);
    vec2                    current        = vec2(HybridLuminance(sky), HybridLuminance(bounce));
    vec2                    difference     = vec2(0), noise = vec2(0);
    vec2                    floorTolerance = .2 * max(current, vec2(.005));
    bool                    historyValid      = hybrid.sampling.w != 0u;
    bool                    classifySpecTiles = (screenProbe.gatherFlags & 8u) != 0u;
    bool                    myNeedsVar        = false;
    bool                    myNeedsGlossy     = false;
    vec3                    decodedNormal     = vec3(0);
    bool                    hasSurface        = false;
    if (inView)
    {
        float depth   = texelFetch(receiverDepth, p, 0).r;
        uvec2 surface = texelFetch(receiverSurface, p, 0).rg;
        if (depth < 1.0 && surface.y != 0u)
        {
            hasSurface = true;
            if (classifySpecTiles)
            {
                vec4 roughSample = texelFetch(receiverRoughness, p, 0);
                myNeedsGlossy    = roughSample.g < float(ZEN_GLOSSY_ROUGHNESS_LIMIT) || GBufferHasCoat(roughSample)
                                || DecodeGBufferAnisotropyStrength(roughSample) > 0.0;
            }
            vec2 normal    = texelFetch(receiverNormal, p, 0).rg;
            vec2 geometric = unpackUnorm2x16(surface.x);
            decodedNormal  = DecodeGBufferNormal(normal);
            packed         = PackedProbeHistoryGuide(floatBitsToUint(depth), packUnorm4x8(vec4(normal, geometric)), surface.y);
            age            = vec2(sampleMass);
            if (historyValid)
            {
                vec3           position = HybridPosition(p);
                GIDenoiseGuide guide    = GIDenoiseGuide(position, decodedNormal, DecodeGBufferNormal(geometric), surface.y, 0.0);
                LoadPixelHistory(p, extent, guide, packed, oldSky, oldBounce);
            }
            if (historyValid && (oldSky.w > 0.0 || oldBounce.w > 0.0))
            {
                difference    = abs(vec2(HybridLuminance(oldSky.rgb), HybridLuminance(oldBounce.rgb)) - current);
                vec2 noiseStd = vec2(0);
                if (any(greaterThan(difference, floorTolerance)))
                {
                    noiseStd = texelFetch(probeNoise, p, 0).rg;
                    noise    = noiseStd * noiseStd;
                }
                vec2 limit = vec2(kPixelHistoryLimit);
                if (hybrid.resolution.w != 0u && gatheredBounce.w > kPixelHistoryLimit)
                {
                    float stationaryLimit =
                        clamp(ProbeHistoryWindow(gatheredBounce.w), kPixelHistoryLimit, 2.0 * kPixelHistoryLimit);
                    limit = mix(limit, vec2(stationaryLimit),
                                lessThanEqual(difference, max(3.0 * noiseStd, floorTolerance)));
                }
                age        = sampleMass + min(vec2(oldSky.w, oldBounce.w), limit) * (1.0 - 1.0 / limit);
                myNeedsVar = any(bvec2(age.x > 1.0 && difference.x > max(3.0 * noiseStd.x, floorTolerance.x),
                                       age.y > 1.0 && difference.y > max(3.0 * noiseStd.y, floorTolerance.y)));
            }
        }
    }
    if (historyValid || classifySpecTiles)
    {
        uint sgBits = (historyValid && subgroupBallot(myNeedsVar) != uvec4(0u) ? 1u : 0u)
                    | (classifySpecTiles && subgroupBallot(myNeedsGlossy) != uvec4(0u) ? 2u : 0u);
        if (subgroupElect())
        {
            warpNeedsVariance[gl_SubgroupID] = sgBits;
        }
        barrier();
        uint anyBits = 0u;
        for (uint s = 0u; s < gl_NumSubgroups; ++s)
        {
            anyBits |= warpNeedsVariance[s];
        }
        if (classifySpecTiles && gl_LocalInvocationIndex == 0u)
        {
            uint bucket     = (anyBits >> 1u) & 1u;
            uint slot       = atomicAdd(specTileArgs[bucket].w, 1u);
            uint newTotal   = slot + 1u;
            atomicMax(specTileArgs[bucket].x, min(newTotal, 256u));
            atomicMax(specTileArgs[bucket].y, (newTotal + 255u) >> 8u);
            uint packedTile = gl_WorkGroupID.x | (gl_WorkGroupID.y << 16u);
            if (bucket == 0u)
            {
                specRoughTiles[slot] = packedTile;
            }
            else
            {
                specGlossyTiles[slot] = packedTile;
            }
        }
        if (historyValid && (anyBits & 1u) != 0u)
        {
            ivec2 local = ivec2(gl_LocalInvocationID.xy);
            LoadGatherLuminance(extent, local, current);
            if (inView)
            {
                vec2 tolerance = max(3.0 * sqrt((noise + GatherVariance(local)) / max(sampleMass, 1e-20)), floorTolerance);
                oldSky.rgb     = ClampPixelHistory(oldSky.rgb, sky, difference.x, tolerance.x);
                oldBounce.rgb  = ClampPixelHistory(oldBounce.rgb, bounce, difference.y, tolerance.y);
            }
        }
    }
    if (inView)
    {
        vec3 filteredSky = age.x > sampleMass ? mix(oldSky.rgb, sky, sampleMass / age.x) : sky;
        imageStore(outputSky, p, vec4(filteredSky, age.x));
#ifdef SCREEN_PROBE_HISTORY_SOURCES
        vec3 sources = vec3(0);
        if (hasSurface)
        {
            GatherProbeSourcesDiffuse(p, decodedNormal, sources);
        }
        imageStore(outputLitSky, p, vec4(filteredSky + sources, age.x));
#endif
        vec3 filteredBounce = age.y > sampleMass ? mix(oldBounce.rgb, bounce, sampleMass / age.y) : bounce;
        imageStore(outputBounce, p, vec4(filteredBounce, age.y));
        imageStore(outputGuide, p, uvec4(packed.depth, packed.normals, packed.identity, 0u));
    }
}
