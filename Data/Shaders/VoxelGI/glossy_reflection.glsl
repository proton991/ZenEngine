#ifndef ZEN_GLOSSY_REFLECTION
#define ZEN_GLOSSY_REFLECTION
#ifndef GLOSSY_CLEAR
#    define DENOISE_GUIDE_ONLY
#    include "gi_denoise_common.glsl"
#    include "hybrid_sampling.glsl"
#endif
#include "Graphics/Shared/ScreenProbeGI.h"
const float kGlossyEdgeResolve   = -2.0; // Render-target marker consumed by GlossyUncovered (mirror edges).
const float kGlossyHistoryFrames = 12.0; // short history for rough or changing paths
// One independent GGX sample per 4x4 receiver footprint, on the existing half-resolution lattice.
const int kRoughProbeSampleStride = 2;
layout(std140, set = 1, binding = 100) uniform uGlossyData
{
    uvec4 extent;     // grid extent, history (bits 0..1), residual environment (bit 2), rough samples (bit 3), pass parameter (filter index or edge-list partition)
    vec4  control;    // temporal, spatial, glossy threshold, mirror threshold
    vec4  projection; // focal/ortho scale, perspective flag, indirect uncovered flag, field compute flag
}
glossy;
struct GlossyHistory
{
    uvec4 position;
    uvec4 normal;
    vec4  slow;
    vec4  fast;
    vec4  moments; // second luminance moment, hit distance, age, first moment
};
// Spatial mass, first luminance moment, and the two sums of squared weights used to
// estimate the effective number of observations of a temporally averaged signal.
vec4 GlossyObservationMomentsVec(vec4 moments, float weight)
{
    vec4 result = vec4(0);
    if (moments.z > 0.0 && weight > 0.0)
    {
        float mean          = moments.w;
        float squaredWeight = weight * weight / moments.z;
        result              = vec4(weight, weight * mean, squaredWeight, squaredWeight * max(moments.x, mean * mean));
    }
    return result;
}
vec4 GlossyObservationMoments(GlossyHistory history, float weight)
{
    return GlossyObservationMomentsVec(history.moments, weight);
}
float GlossyEffectiveSampleCount(vec4 moments)
{
    float count = moments.z > 0.0 ? moments.x * moments.x / moments.z : 0.0;
    return moments.w > 0.0 ? min(count, moments.y * moments.y / moments.w) : count;
}
#if defined(GLOSSY_CLAMP)
#    define GLOSSY_ACCESS
#elif defined(GLOSSY_HISTORY_WRITE)
#    define GLOSSY_ACCESS writeonly
#else
#    define GLOSSY_ACCESS readonly
#endif
#ifndef GLOSSY_UNCOVERED_ONLY
layout(std430, set = 1, binding = 101) GLOSSY_ACCESS buffer GlossyCurrent
{
    GlossyHistory glossyCurrent[];
};
#ifdef GLOSSY_CLEAR
#    define GLOSSY_PREVIOUS writeonly
#else
#    define GLOSSY_PREVIOUS readonly
#endif
layout(std430, set = 1, binding = 102) GLOSSY_PREVIOUS buffer GlossyPrevious
{
    GlossyHistory glossyPrevious[];
};
#endif
#ifdef GLOSSY_RAW_WRITE
#    define GLOSSY_RAW_ACCESS writeonly
#else
#    define GLOSSY_RAW_ACCESS readonly
#endif
#if defined(GLOSSY_RAW_WRITE) || defined(GLOSSY_RAW_READ)
layout(std430, set = 1, binding = 103) GLOSSY_RAW_ACCESS buffer GlossyRaw
{
    vec4 glossyRaw[];
};
#endif
#ifdef GLOSSY_FILTER_READ
layout(std430, set = 1, binding = 104) readonly buffer GlossyFiltered
{
    vec4 glossyFiltered[];
};
#endif
#ifdef GLOSSY_FILTER_WRITE
layout(std430, set = 1, binding = 105) writeonly buffer GlossyOutput
{
    vec4 glossyOutput[];
};
#endif
#if defined(GLOSSY_TILE_MASK_WRITE)
layout(std430, set = 1, binding = 184) writeonly buffer GlossyTileMask
{
    uint glossyTileMask[];
};
#elif defined(GLOSSY_TILE_MASK_READ)
layout(std430, set = 1, binding = 184) readonly buffer GlossyTileMask
{
    uint glossyTileMask[];
};
#endif
#if defined(GLOSSY_UNCOVERED_RESET)
layout(std430, set = 1, binding = 153) writeonly buffer GlossyUncoveredArgs
{
    uvec4 glossyUncoveredArgs;
};
layout(std430, set = 1, binding = 169) writeonly buffer GlossyEdgeArgs
{
    uvec4 glossyEdgeArgs;
    uvec4 glossyDirectEdgeArgs;
};
#elif defined(GLOSSY_UNCOVERED_WRITE)
layout(std430, set = 1, binding = 153) buffer GlossyUncoveredArgs
{
    uvec4 glossyUncoveredArgs;
};
layout(std430, set = 1, binding = 154) writeonly buffer GlossyUncoveredPixels
{
    uint glossyUncoveredPixels[];
};
#    ifndef SCREEN_PROBE_ROUGH_ONLY
layout(std430, set = 1, binding = 169) buffer GlossyEdgeArgs
{
    uvec4 glossyEdgeArgs;
    uvec4 glossyDirectEdgeArgs;
};
layout(std430, set = 1, binding = 170) writeonly buffer GlossyEdgePixels
{
    uint glossyEdgePixels[];
};
#    endif
#elif defined(GLOSSY_UNCOVERED_READ)
layout(std430, set = 1, binding = 153) readonly buffer GlossyUncoveredArgs
{
    uvec4 glossyUncoveredArgs;
};
layout(std430, set = 1, binding = 154) readonly buffer GlossyUncoveredPixels
{
    uint glossyUncoveredPixels[];
};
#endif
struct GlossyPrimaryHitRecord
{
    uvec4 a; // x: flags (bits 0..7) | (geom << 8), y: inst, z: prim, w: packUnorm2x16(bary)
    uvec4 b; // x: oct(primDir), y: primHitT, z: oct(directDir), w: directHitT
};
const uint kGlossyHitPrimary      = 1u;
const uint kGlossyHitDirect       = 2u;
const uint kGlossyHitMirror       = 4u;
const uint kGlossyHitRegular      = 8u;
const uint kGlossyHitResidualSky  = 16u;
const uint kGlossyHitDirectMissed = 32u;
#if defined(GLOSSY_HITS_WRITE)
layout(std430, set = 1, binding = 155) writeonly buffer GlossyPrimaryHits
{
    GlossyPrimaryHitRecord glossyPrimaryHits[];
};
layout(std430, set = 1, binding = 156) writeonly buffer GlossyDirectHits
{
    uvec4 glossyDirectHits[];
};
layout(std430, set = 1, binding = 157) buffer GlossyBounceArgs
{
    uvec4 glossyBounceArgs;
};
layout(std430, set = 1, binding = 158) writeonly buffer GlossyBounceList
{
    uint glossyBounceList[];
};
layout(std430, set = 1, binding = 162) buffer GlossyShadeArgs
{
    uvec4 glossyShadeArgs;
};
layout(std430, set = 1, binding = 163) writeonly buffer GlossyShadeList
{
    uint glossyShadeList[];
};
#elif defined(GLOSSY_HITS_READ)
layout(std430, set = 1, binding = 155) readonly buffer GlossyPrimaryHits
{
    GlossyPrimaryHitRecord glossyPrimaryHits[];
};
layout(std430, set = 1, binding = 156) readonly buffer GlossyDirectHits
{
    uvec4 glossyDirectHits[];
};
layout(std430, set = 1, binding = 157) buffer GlossyBounceArgs
{
    uvec4 glossyBounceArgs;
};
layout(std430, set = 1, binding = 158) writeonly buffer GlossyBounceList
{
    uint glossyBounceList[];
};
layout(std430, set = 1, binding = 162) readonly buffer GlossyShadeArgs
{
    uvec4 glossyShadeArgs;
};
layout(std430, set = 1, binding = 163) readonly buffer GlossyShadeList
{
    uint glossyShadeList[];
};
#elif defined(GLOSSY_BOUNCE_READ)
layout(std430, set = 1, binding = 157) readonly buffer GlossyBounceArgs
{
    uvec4 glossyBounceArgs;
};
layout(std430, set = 1, binding = 158) readonly buffer GlossyBounceList
{
    uint glossyBounceList[];
};
#endif
GlossyHistory GlossyEmpty()
{
    return GlossyHistory(uvec4(0), uvec4(0), vec4(0, 0, 0, 1), vec4(0, 0, 0, 1), vec4(0));
}
#ifndef GLOSSY_CLEAR
layout(set = 1, binding = 146) uniform sampler2D receiverAlbedo;

GIDenoiseGuide GlossyGuide(ivec2 pixel)
{
    GIDenoiseGuide guide   = DenoiseGuide(pixel);
    vec4           surface = texelFetch(receiverRoughness, pixel, 0);
    if (GBufferHasCoat(surface))
    {
        guide.normal    = DecodeGBufferCoat(surface);
        guide.roughness = DecodeGBufferCoatRoughness(texelFetch(receiverAlbedo, pixel, 0).a);
    }
    return guide;
}
float GlossyMetallic(vec4 surface)
{
    return GBufferHasCoat(surface) ? 0.0 : surface.r;
}
GIDenoiseGuide GlossyUnpackGuide(uvec4 posId, uvec4 normInfo, out float outAniso)
{
    vec2 surface = unpackUnorm2x16(normInfo.z);
    outAniso     = surface.y;
    normInfo.z   = floatBitsToUint(surface.x);
    return DenoiseUnpackGuide(posId, normInfo);
}
GIDenoiseGuide GlossyHistoryGuide(GlossyHistory history, bool includeRoughSamples)
{
    // Every R8 UNORM receiver roughness is exactly representable in UNORM16.
    uvec4 normal = history.normal;
    vec2 surface = unpackUnorm2x16(normal.z);
    normal.z = floatBitsToUint(surface.x);
    GIDenoiseGuide guide = DenoiseUnpackGuide(history.position, normal);
    if (!includeRoughSamples && surface.x >= glossy.control.z && surface.y == 0.0)
    {
        guide.identity = 0u;
    }
    return guide;
}
GIDenoiseGuide GlossyHistoryGuide(GlossyHistory history)
{
    return GlossyHistoryGuide(history, false);
}
float GlossyHistoryAnisotropy(GlossyHistory history)
{
    return unpackUnorm2x16(history.normal.z).y;
}
float GlossyEffectiveRoughness(float roughness, float anisotropy)
{
    float effective = roughness;
    if (anisotropy > 0.0)
    {
        float ab  = max(roughness * roughness, 0.0016);
        float at  = mix(ab, 1.0, anisotropy * anisotropy);
        effective = mix(roughness, sqrt(at), 0.5);
    }
    return effective;
}
// Filtered importance sampling of a secondary highlight. A VNDF observation covers
// 1/(N*p) steradians, with p = D(H)*G1(V)/(4*N.V). A GGX lobe at normal incidence
// has peak density 1/(4*pi*alpha^2). Match these areas in the same slope units used
// by the light cone. The observation is bounded by the parent lobe.
float GlossyObservationRoughness(GIDenoiseGuide guide, vec3 direction, float anisotropy, vec3 tangent, vec3 bitangent)
{
    vec3 view         = DenoiseView(guide.position);
    vec3 halfVector   = view + direction;
    halfVector       *= inversesqrt(max(dot(halfVector, halfVector), 1e-20));
    float nv          = max(dot(guide.normal, view), 1e-5);
    float nh          = clamp(dot(guide.normal, halfVector), 0.0, 1.0);
    float ab          = max(guide.roughness * guide.roughness, 0.0016);
    float at          = mix(ab, 1.0, anisotropy * anisotropy);
    float slopeTerm   = (1.0 - nh * nh) / (ab * ab) + nh * nh;
    float viewLength  = sqrt(ab * ab + (1.0 - ab * ab) * nv * nv);
    if (anisotropy > 0.0)
    {
        vec2 axes       = vec2(at, ab);
        vec2 halfSlopes = vec2(dot(tangent, halfVector), dot(bitangent, halfVector)) / axes;
        vec2 viewSlopes = vec2(dot(tangent, view), dot(bitangent, view)) * axes;
        slopeTerm       = dot(halfSlopes, halfSlopes) + nh * nh;
        viewLength      = sqrt(dot(viewSlopes, viewSlopes) + nv * nv);
    }
    float areaScale = sqrt(at * ab);
    float alpha     = areaScale * slopeTerm * sqrt((nv + viewLength) / (2.0 * kGlossyHistoryFrames));
    return sqrt(min(alpha, areaScale));
}
bool GlossyInView(ivec2 p)
{
    return all(greaterThanEqual(p, ivec2(0))) && all(lessThan(p, ivec2(glossy.extent.xy)));
}
uint GlossyIndex(ivec2 p)
{
    return uint(p.x) + uint(p.y) * glossy.extent.x;
}
ivec2 GlossyPixel(ivec2 p)
{
    return min(p * ZEN_GLOSSY_RECEIVER_SPACING + ZEN_GLOSSY_RECEIVER_SPACING / 2, ivec2(hybrid.resolution.xy) - 1);
}
// Invert the receiver lattice, including the shortened interval at a partial edge tile.
vec2 GlossyCoordinate(vec2 pixel)
{
    ivec2 last     = ivec2(glossy.extent.xy) - 1;
    vec2  previous = vec2(GlossyPixel(last - 1));
    vec2  regular  = (pixel - float(ZEN_GLOSSY_RECEIVER_SPACING / 2)) / float(ZEN_GLOSSY_RECEIVER_SPACING);
    vec2  edge     = vec2(last - 1) + (pixel - previous) / max(vec2(GlossyPixel(last)) - previous, vec2(1));
    return mix(regular, edge, greaterThan(pixel, previous));
}
bool GlossyViewDirectionsUnchanged()
{
    return hybrid.previousViewPosition == sceneUbo.viewPosition
        && (sceneUbo.viewPosition.w >= .5 || hybrid.previousViewDirection.xyz == sceneUbo.lightInfo.yzw);
}
bool GlossyReceiver(GIDenoiseGuide guide, float anisotropy)
{
    return guide.identity != 0u && (guide.roughness < glossy.control.z || anisotropy > 0.0) && hybrid.rejection.y > 0.0;
}
bool GlossyProbeSample(ivec2 tile, GIDenoiseGuide guide, float anisotropy)
{
    return (glossy.extent.z & 8u) != 0u && guide.identity != 0u && guide.roughness >= glossy.control.z
        && anisotropy == 0.0 && all(equal(tile % kRoughProbeSampleStride, ivec2(0)));
}
bool GlossyReceiver(GIDenoiseGuide guide)
{
    return GlossyReceiver(guide, 0.0);
}
bool GlossyDeterministicMirror(GIDenoiseGuide guide, float anisotropy)
{
    return anisotropy <= 0.0 && guide.roughness < glossy.control.w && hybrid.provider.x != 0u;
}
bool GlossyDeterministicMirror(GIDenoiseGuide guide)
{
    return GlossyDeterministicMirror(guide, 0.0);
}
bool GlossyHasReflectedLights()
{
    return hybrid.provider.x != 0u && hybrid.reflection.x != 0u
        && (sceneUbo.lightInfo.x > 0.0 || sceneUbo.cameraLight.colorIntensity.w > 0.0
            || ((glossy.extent.z & 4u) != 0u && sceneUbo.environment.x * sceneUbo.environment.z > 0.0));
}
bool GlossyEdgeContrast(vec4 low, vec4 high)
{
    vec3 tolerance = 0.1 * max(high.rgb, vec3(0)) + vec3(.003);
    return high.a - low.a > .25 || any(greaterThan(high.rgb - low.rgb, tolerance));
}
float GlossyLuma(vec3 value)
{
    return dot(value, vec3(.2126, .7152, .0722));
}
// Integral of the smaller of two coaxial isotropic GGX slope densities. They
// cross at squared slope alpha0 * alpha1. Identical lobes have unit overlap.
float GlossySlopeOverlap(float roughness0, float roughness1)
{
    float a = roughness0 * roughness0;
    float b = roughness1 * roughness1;
    return 2.0 * min(a, b) / max(a + b, 1e-8);
}
// Curvature- and normal-map-aware surface weight for rough glossy receivers. Uses the midpoint
// geometric plane test so chords on spheres agree with zero plane error, while allowing coplanar
// normal-mapped surfaces to share sky-subtracted hit radiance and visibility cleanly.
float GlossyRoughSurfaceWeightPreLobe(GIDenoiseGuide center,
                                      float          centerAniso,
                                      GIDenoiseGuide other,
                                      float          otherAniso,
                                      vec3           centerLobe,
                                      vec3           sampleLobe,
                                      float          planeLimit,
                                      float          coplanarFloor,
                                      bool           angularOverlap)
{
    float weight        = 0.0;
    bool  centerIsAniso = centerAniso > 0.0;
    bool  otherIsAniso  = otherAniso > 0.0;
    if (center.identity != 0u && center.identity == other.identity && centerIsAniso == otherIsAniso
        && (otherIsAniso || other.roughness >= glossy.control.w))
    {
        float geomCos = dot(center.geometric, other.geometric);
        if (geomCos >= 0.6)
        {
            vec3  deltaPos = other.position - center.position;
            vec3  midGeom  = center.geometric + other.geometric;
            float midLenSq = dot(midGeom, midGeom);
            float midPlane = midLenSq > 1e-6 ? abs(dot(deltaPos, midGeom * inversesqrt(midLenSq))) : planeLimit + 1.0;
            if (midPlane <= planeLimit)
            {
                float effRough    = GlossyEffectiveRoughness(center.roughness, centerAniso);
                float planeWeight = exp2((-midPlane * 1.44269504) / max(planeLimit * 0.5, 1e-8));
                float roughWeight =
                    (angularOverlap && !centerIsAniso)
                        ? GlossySlopeOverlap(center.roughness, other.roughness)
                        : exp2((-abs(center.roughness - other.roughness) * 16.0 - abs(centerAniso - otherAniso) * 8.0)
                               * 1.44269504);
                float normalCos    = max(dot(center.normal, other.normal), 0.0);
                float lobeCos      = max(dot(centerLobe, sampleLobe), 0.0);
                float coplanar     = smoothstep(0.95, 0.995, geomCos);
                float lobeWidth    = mix(max(effRough * effRough, 0.02), max(2.5 * effRough * effRough, 0.05), coplanar);
                float lobeWeight   = exp2((-(1.0 - lobeCos) * 1.44269504) / lobeWidth);
                float geomWeight   = mix(max(geomCos * geomCos * geomCos, 0.0), 1.0, coplanar);
                float angularFloor = coplanar * coplanarFloor * smoothstep(0.10, 0.28, effRough);
                weight             = planeWeight * roughWeight * geomWeight * mix(angularFloor, 1.0, normalCos * lobeWeight);
            }
        }
    }
    return weight;
}
float GlossyRoughSurfaceWeight(GIDenoiseGuide center,
                               float          centerAniso,
                               GIDenoiseGuide other,
                               float          otherAniso,
                               vec3           centerLobe,
                               float          planeLimit,
                               float          coplanarFloor,
                               bool           angularOverlap)
{
    float weight        = 0.0;
    bool  centerIsAniso = centerAniso > 0.0;
    bool  otherIsAniso  = otherAniso > 0.0;
    if (center.identity != 0u && center.identity == other.identity && centerIsAniso == otherIsAniso
        && (otherIsAniso || other.roughness >= glossy.control.w))
    {
        float geomCos = dot(center.geometric, other.geometric);
        if (geomCos >= 0.6)
        {
            vec3  deltaPos = other.position - center.position;
            vec3  midGeom  = center.geometric + other.geometric;
            float midLenSq = dot(midGeom, midGeom);
            float midPlane = midLenSq > 1e-6 ? abs(dot(deltaPos, midGeom * inversesqrt(midLenSq))) : planeLimit + 1.0;
            if (midPlane <= planeLimit)
            {
                vec3  sampleLobe   = reflect(-DenoiseView(other.position), other.normal);
                float effRough     = GlossyEffectiveRoughness(center.roughness, centerAniso);
                float planeWeight  = exp2((-midPlane * 1.44269504) / max(planeLimit * 0.5, 1e-8));
                float roughWeight  =
                    (angularOverlap && !centerIsAniso)
                        ? GlossySlopeOverlap(center.roughness, other.roughness)
                        : exp2((-abs(center.roughness - other.roughness) * 16.0 - abs(centerAniso - otherAniso) * 8.0)
                               * 1.44269504);
                float normalCos    = max(dot(center.normal, other.normal), 0.0);
                float lobeCos      = max(dot(centerLobe, sampleLobe), 0.0);
                float coplanar     = smoothstep(0.95, 0.995, geomCos);
                float lobeWidth    = mix(max(effRough * effRough, 0.02), max(2.5 * effRough * effRough, 0.05), coplanar);
                float lobeWeight   = exp2((-(1.0 - lobeCos) * 1.44269504) / lobeWidth);
                float geomWeight   = mix(max(geomCos * geomCos * geomCos, 0.0), 1.0, coplanar);
                float angularFloor = coplanar * coplanarFloor * smoothstep(0.10, 0.28, effRough);
                weight             = planeWeight * roughWeight * geomWeight * mix(angularFloor, 1.0, normalCos * lobeWeight);
            }
        }
    }
    return weight;
}
float GlossyRoughSurfaceWeight(GIDenoiseGuide center,
                               float          centerAniso,
                               GIDenoiseGuide other,
                               float          otherAniso,
                               vec3           centerLobe,
                               float          planeLimit,
                               float          coplanarFloor)
{
    return GlossyRoughSurfaceWeight(center, centerAniso, other, otherAniso, centerLobe, planeLimit, coplanarFloor, false);
}
// Curvature-aware temporal history compatibility for rough/anisotropic glossy receivers.
// Uses the midpoint geometric plane test so surface reprojection across curved sphere facets
// preserves temporal accumulation during camera motion while still rejecting corners and depth edges.
bool GlossyRoughHistoryCompatible(GIDenoiseGuide center,
                                  float          centerAniso,
                                  GIDenoiseGuide oldGuide,
                                  float          oldAniso)
{
    bool valid = false;
    if (center.identity != 0u && center.identity == oldGuide.identity
        && (centerAniso > 0.0) == (oldAniso > 0.0) && abs(centerAniso - oldAniso) <= 0.15
        && (oldAniso > 0.0 || oldGuide.roughness >= glossy.control.w)
        && abs(center.roughness - oldGuide.roughness) <= HybridReflectionRoughnessTolerance(center.roughness))
    {
        float planeLimit = DenoisePlaneLimit(center.position);
        vec3  deltaPos   = oldGuide.position - center.position;
        vec3  midGeom    = center.geometric + oldGuide.geometric;
        float midLenSq   = dot(midGeom, midGeom);
        float midPlane   = midLenSq > 1e-6 ? abs(dot(deltaPos, midGeom * inversesqrt(midLenSq))) : planeLimit + 1.0;
        float geomCos    = dot(center.geometric, oldGuide.geometric);
        float effRough   = GlossyEffectiveRoughness(center.roughness, centerAniso);
        float normLimit  = mix(0.97, 0.85, effRough * effRough);
        valid            = geomCos >= 0.75 && midPlane <= planeLimit && dot(center.normal, oldGuide.normal) >= normLimit;
    }
    return valid;
}
#endif
#endif
