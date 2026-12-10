#if !defined(GLOSSY_TRACE_UNCOVERED) && !defined(GLOSSY_TRACE_EDGE_SHADE)
#    define GLOSSY_RAW_WRITE
#    ifdef GLOSSY_TRACE_BOUNCE
#        define GLOSSY_BOUNCE_READ
#    endif
#elif defined(GLOSSY_TRACE_UNCOVERED)
#    define GLOSSY_UNCOVERED_READ
#    if !defined(HYBRID_FIELD_TRAVERSAL)
#        define GLOSSY_RAW_READ
#    endif
#endif
#include "glossy_reflection.glsl"
#ifdef HYBRID_FIELD_TRAVERSAL
#    define NATIVE_FIELD_ENDPOINT
#    define HYBRID_NO_GUIDE
#    include "native_field.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
#else
#    include "hybrid_provider.glsl"
#    ifdef GLOSSY_RAY_QUERY
#        ifdef GLOSSY_TRACE_UNCOVERED
layout(local_size_x = 64, local_size_y = 1) in;
#        else
layout(local_size_x = 16, local_size_y = 8) in;
#        endif
#        include "../ShadowMapping/light_occluders.glsl"
#        include "ray_radiance_payload.glsl"
struct GlossyQueryPayload
{
    uint  skipNormalMap;
    uint  seed;
    uint  continuation;
    vec3  continuationTransmittance;
    uvec2 reflectedLobe;
    uvec2 reflectedGeometry;
    vec3  rayDirection;
    float hitDistance;
};
GlossyQueryPayload hitPayload;
uvec3              rayShading;
HybridRayResult GlossyQueryTrace(vec3 origin, vec3 direction)
{
    hitPayload.skipNormalMap             = rayShading.y;
    hitPayload.seed                      = rayShading.x;
    hitPayload.continuation              = 0u;
    hitPayload.continuationTransmittance = vec3(0.0);
    hitPayload.reflectedLobe             = uvec2(0u);
    hitPayload.reflectedGeometry         = uvec2(~0u);
    hitPayload.rayDirection              = direction;
    hitPayload.hitDistance               = 0.0;
    rayQueryEXT     query;
    HybridRayResult result = MakeHybridRayResult(false, origin, vec3(0), ivec3(-1), true);
    if (HardwareTraverse(query, origin, direction, 1e20, true, ZEN_RAY_MASK_ALL))
    {
        if (rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionTriangleEXT)
        {
            uint  inst          = rayQueryGetIntersectionInstanceCustomIndexEXT(query, true);
            uint  geom          = rayQueryGetIntersectionGeometryIndexEXT(query, true);
            uint  prim          = rayQueryGetIntersectionPrimitiveIndexEXT(query, true);
            uvec4 triangle      = RayTriangle(inst, geom, prim);
            result.hit          = true;
            result.triangle     = triangle;
            result.barycentrics = rayQueryGetIntersectionBarycentricsEXT(query, true);
            RaySurfaceGeometry(triangle, RayVertexIndices(triangle), result.barycentrics, result.position, result.normal);
            if (dot(result.normal, direction) >= 0.0)
            {
                result.normal = -result.normal;
            }
            result.cell                  = ivec3(floor((result.position - gi.gridMinVoxelSize.xyz) / gi.gridMinVoxelSize.w));
            hitPayload.reflectedGeometry = uvec2(inst, geom);
            hitPayload.hitDistance       = rayQueryGetIntersectionTEXT(query, true);
        }
    }
    return result;
}
#        define GlossyTraceSurface(origin, direction) GlossyQueryTrace(origin, direction)
#    else
#        define GlossyTraceSurface(origin, direction) HardwareTraceRay(origin, direction, 1e20, true)
#    endif
#endif
layout(set = 1, binding = 7) uniform samplerCube coneEnvironmentMap;
#include "hybrid_environment_specular.glsl"
#ifndef HYBRID_FIELD_TRAVERSAL
#    include "environment_sampling.glsl"
#    include "screen_probe_source_lights.glsl"
#    ifdef GLOSSY_RAY_QUERY
#        include "ray_hit_lighting.glsl"
#    else
#        include "ray_layer_transport.glsl"
layout(set = 1, binding = 6) uniform samplerCube envIrradianceMap;
#    endif
#endif
vec3 GlossyEscapedSky(vec3 direction, float skyLod, bool residualSky, float skyScale)
{
    vec3 radiance = vec3(0);
    if (skyScale > 0.0)
    {
        vec3 cubeDirection = EnvironmentDirection(direction);
#ifndef HYBRID_FIELD_TRAVERSAL
        if (!residualSky || !EnvironmentCubeDirectionIsSource(cubeDirection))
#endif
        {
            radiance = textureLod(coneEnvironmentMap, cubeDirection, skyLod).rgb * skyScale;
        }
    }
    return radiance;
}
#ifndef HYBRID_FIELD_TRAVERSAL
// Integrate one more reflection at an opaque hit. Raygen issues successive rays at the
// existing stack depth. Every terminal hit still evaluates lights, emission and visible sky.
vec3 GlossyReflectedScene(HybridRayResult surface,
                          vec3            incoming,
                          uvec2           packedLobe,
                          uint            seed,
                          float           skyScale,
                          vec3            diffuseResponse)
{
    vec4  lobe    = unpackUnorm4x8(packedLobe.y);
    vec3  normal  = DecodeGBufferNormal(unpackUnorm2x16(packedLobe.x));
    vec3  origin  = HybridTraceOrigin(surface.position, surface.normal, 0.0);
    bool  diffuse = any(greaterThan(diffuseResponse, vec3(0)));
    bool  sharp   = !diffuse && lobe.a < glossy.control.w;
    uint  count   = diffuse ? 2u : (sharp ? 1u : 4u);
    float alpha   = max(lobe.a * lobe.a, 0.0016);
    vec3  sum = vec3(0), openSky = vec3(0), totalSky = vec3(0);
    float openWeight = 0.0, totalWeight = 0.0;
    bool  cachedSources = (glossy.extent.z & 4u) != 0u;
    for (uint i = 0u; i < count; ++i)
    {
        vec3  direction;
        float sampleWeight = 1.0;
        float skyRoughness = 0.0;
        if (diffuse)
        {
            bool importance =
                environmentSourceCount > 0u && environmentRows[ZEN_ENVIRONMENT_IMPORTANCE_ROWS] > 0.0 && skyScale > 0.0;
            vec2  u = vec2(importance ? 0.5 : (float(i) + .5) / float(count), fract(float(i) * 0.5 + .25));
            float pdf;
            direction       = importance && i == 0u ? SampleEnvironment(u, pdf) : HybridCosineSample(normal, u, pdf);
            float cosinePdf = max(dot(normal, direction), 0.0) / HYBRID_PI;
            sampleWeight    = importance ? cosinePdf / max(.5 * (cosinePdf + EnvironmentPDF(direction)), 1e-20) : 1.0;
            if (sampleWeight == 0.0 || dot(surface.normal, direction) <= 0.0)
            {
                continue;
            }
        }
        else if (sharp)
        {
            direction = reflect(incoming, normal);
        }
        else
        {
            // Stratify the radial GGX quantile evenly across [0, 1) so no tail sample receives disproportionate weight.
            vec2 u    = vec2((float(i) + 0.5) / float(count), fract((float(i) + 0.5) * 0.61803399 + 0.25));
            direction = HybridGGXSample(normal, -incoming, lobe.a, u);
            float nl  = dot(normal, direction);
            if (nl <= 0.0)
            {
                continue;
            }
            sampleWeight = HybridSmithG1(nl, alpha);
            // Each stratum represents a solid angle inversely proportional to the
            // VNDF reflection density. Integrate the sky over that angular support.
            float nv  = max(dot(normal, -incoming), 1e-5);
            float nh  = max(dot(normalize(direction - incoming), normal), 0.0);
            float a2  = alpha * alpha;
            float d   = 1.0 + (a2 - 1.0) * nh * nh;
            float pdf = a2 * HybridSmithG1(nv, alpha) / (4.0 * HYBRID_PI * nv * d * d);
            // A GGX lobe at normal incidence has peak density 1/(4 pi alpha^2).
            skyRoughness = pow(min(1.0 / (4.0 * HYBRID_PI * float(count) * pdf), 1.0), .25);
        }
        direction            = HybridClampReflectionDirection(direction, surface.normal);
        vec3 skySample =
            GlossyEscapedSky(direction, skyRoughness * float(textureQueryLevels(coneEnvironmentMap) - 1), false, skyScale);
        totalSky            += skySample * sampleWeight;
        totalWeight         += sampleWeight;
        rayShading.x         = seed;
        rayShading.y         = kGlossyMirrorEndpoint | (cachedSources ? kGlossyResidualSky : 0u);
        if (!diffuse && !sharp)
        {
            rayShading.y = kGlossySampledRough | kGlossyDirectCone | packUnorm4x8(vec4(0, 0, skyRoughness, 0));
        }
        HybridRayResult hit  = GlossyTraceSurface(origin, direction);
        if (hit.hit)
        {
            vec3     endpoint;
            RayLayer layer = ReadRayLayer(hit, direction, seed, endpoint);
            if (layer.crossing != 0u)
            {
                endpoint +=
                    TransmittedHitRadiance(layer, direction, length(hit.position - origin), seed, 1.0, skyScale, 0.0, false);
            }
            sum += endpoint * sampleWeight;
        }
        else if (hit.valid)
        {
            openSky    += skySample * sampleWeight;
            openWeight += sampleWeight;
        }
    }
    // Preserve the preintegrated GGX sky when the lobe is open. Use the samples only for
    // visibility and intercepted surface radiance, including the light from an opaque floor.
    vec3 sky = (diffuse ? textureLod(envIrradianceMap, EnvironmentDirection(normal), 0.0).rgb
                        : MaterialEnvironment(reflect(incoming, normal), lobe.a))
             * skyScale;
    vec3 visibility =
        mix(vec3(openWeight / max(totalWeight, 1e-20)), openSky / max(totalSky, vec3(1e-20)), greaterThan(totalSky, vec3(0)));
    vec3 escaped  = sky * visibility;
    vec3 response = diffuse ? diffuseResponse : lobe.rgb;
    return response * (sum / (diffuse ? float(count) : max(totalWeight, 1e-20)) + escaped);
}
// Rough-receiver second bounce: trace one VNDF ray with the receiver's GGX footprint convolved
// into the secondary lobe and keep kGlossySampledRough active so unconvolved HDR sun or
// point-light specular peaks cannot enter temporal history.
vec3 GlossyReflectedRough(HybridRayResult surface,
                          vec3            incoming,
                          uvec2           packedLobe,
                          uint            seed,
                          float           skyScale,
                          float           receiverRoughness,
                          bool            residualSky)
{
    vec4  lobe         = unpackUnorm4x8(packedLobe.y);
    vec3  normal       = DecodeGBufferNormal(unpackUnorm2x16(packedLobe.x));
    vec3  origin       = HybridTraceOrigin(surface.position, surface.normal, 0.0);
    float hitAlpha     = lobe.a * lobe.a;
    float coneAlpha    = receiverRoughness * receiverRoughness;
    float envRoughness = sqrt(min(sqrt(hitAlpha * hitAlpha + coneAlpha * coneAlpha), 1.0));
    vec3  direction;
    if (lobe.a < glossy.control.w)
    {
        direction = reflect(incoming, normal);
    }
    else
    {
        vec2 u    = vec2(uvec2(HybridHash(seed ^ 0x68bc21ebu), HybridHash(seed ^ 0x02e5be93u)) >> 8) / 16777216.0;
        direction = HybridGGXSample(normal, -incoming, lobe.a, u);
        float nl  = dot(normal, direction);
        if (nl <= 0.0)
        {
            direction -= 2.0 * nl * normal;
        }
    }
    direction                = HybridClampReflectionDirection(direction, surface.normal);
    uint footprint           = packUnorm4x8(vec4(0, 0, envRoughness, 0));
    rayShading.x             = seed;
    rayShading.y             = kGlossySampledRough | (residualSky ? kGlossyResidualSky : 0u) | footprint;
    HybridRayResult hit      = GlossyTraceSurface(origin, direction);
    vec3            radiance = vec3(0);
    if (hit.hit)
    {
        vec3     endpoint;
        RayLayer layer = ReadRayLayer(hit, direction, seed, endpoint);
        if (layer.crossing != 0u)
        {
            float transRough = residualSky ? GlossyResidualSkySafeRoughness(direction, receiverRoughness) : envRoughness;
            float transLod   = transRough * float(textureQueryLevels(coneEnvironmentMap) - 1);
            endpoint += TransmittedHitRadiance(layer, direction, length(hit.position - origin), seed, 1.0, skyScale, transLod,
                                               residualSky);
        }
        radiance = endpoint;
    }
    else if (hit.valid && skyScale > 0.0)
    {
        // When compact HDR environment sources are separated onto the deterministic direct cone,
        // evaluate only the smooth residual sky at a prefilter LOD that cannot bleed source tiles
        // back into temporal history.
        if (residualSky)
        {
            float safeLod = GlossyResidualSkySafeRoughness(direction, receiverRoughness)
                          * float(textureQueryLevels(coneEnvironmentMap) - 1);
            radiance      = GlossyEscapedSky(direction, safeLod, true, skyScale);
        }
        else
        {
            radiance = MaterialEnvironment(reflect(incoming, normal), envRoughness) * skyScale;
        }
    }
    return lobe.rgb * radiance;
}
#endif
vec4 GlossyTraceRay(GIDenoiseGuide guide,
                    vec3           direction,
                    uint           seed,
                    bool           mirror,
                    bool           residualSky,
                    bool           prefilterSky,
                    out float      distance,
                    out uvec2      geometry,
                    float          pairedRoughness,
                    float          sampleRoughness)
{
    vec4 value = vec4(0);
    distance   = -1.0;
    geometry   = uvec2(~0u);
    if (dot(guide.geometric, guide.geometric) > 0.0)
    {
        direction      = HybridClampReflectionDirection(direction, guide.geometric);
        float hitGain  = hybrid.reflection.x != 0u ? gi.volume.w : 0.0;
        float skyScale = sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y;
#ifdef GLOSSY_TRACE_UNCOVERED
        float skyLod  = (mirror || !prefilterSky)
                          ? 0.0
                          : clamp(guide.roughness, 0.04, 1.0) * float(textureQueryLevels(coneEnvironmentMap) - 1);
        bool  closest = hybrid.reflection.x != 0u;
#else
        // The sampled GGX directions already integrate the lobe, and prefiltered mips would bleed
        // excluded environment-source energy back into residual sky rays.
        const float skyLod = 0.0;
        // The glossy history also needs hit distance for its spatial filter.
        const bool closest = true;
#endif
#ifdef HYBRID_FIELD_TRAVERSAL
        HybridRayResult hit         = NativeTraceRay(guide.position, guide.geometric, direction, 1e20, closest);
        bool            escaped     = hit.valid && !hit.hit;
        vec3            hitRadiance = hit.hit && hybrid.reflection.x != 0u ? NativeFieldRadiance(hit, seed) * hitGain : vec3(0);
        vec3            skyRadiance = escaped && !mirror ? GlossyEscapedSky(direction, skyLod, false, skyScale) : vec3(0);
        value                       = vec4(hitRadiance + skyRadiance, float(escaped));
        distance                    = hit.hit ? length(hit.position - guide.position) : -1.0;
#else
        if (!closest)
        {
            vec3 skyT = HardwareRayTransmittance(HybridTraceOrigin(guide.position, guide.geometric, 0.0), direction, 1e20);
            if (mirror)
            {
                bool pureBinary = all(lessThanEqual(skyT, vec3(0.0))) || all(greaterThanEqual(skyT, vec3(1.0)));
                if (pureBinary)
                {
                    value = vec4(0.0, 0.0, 0.0, skyT.x);
                }
                else
                {
                    vec3 envColor = textureLod(coneEnvironmentMap, EnvironmentDirection(direction), 0.0).rgb * skyScale;
                    value         = vec4(envColor * skyT, 0.0);
                }
            }
            else
            {
                value = vec4(skyT * GlossyEscapedSky(direction, skyLod, residualSky, skyScale), HybridLuminance(skyT));
            }
        }
        else
        {
            vec3 origin     = HybridTraceOrigin(guide.position, guide.geometric, 0.0);
            uint footprint =
                packUnorm4x8(vec4(0, 0, pairedRoughness > 0.0 ? pairedRoughness : guide.roughness, sampleRoughness));
            uint roughFlags = kGlossySampledRough | footprint | (residualSky ? kGlossyResidualSky : 0u)
                            | (guide.roughness < glossy.control.z ? kGlossyReturnLobe : 0u);
#    ifdef GLOSSY_TRACE_UNCOVERED
            if (!mirror && guide.roughness < glossy.control.z && GlossyHasReflectedLights() && gi.lighting.x > 0.0)
            {
                roughFlags |= kGlossyDirectCone;
            }
#    else
            roughFlags |= pairedRoughness > 0.0 ? kGlossyPairedDirect : kGlossySampleLocalLights;
#    endif
            rayShading          = uvec3(seed,
                                        mirror ? (kGlossyMirrorEndpoint | kGlossyReturnLobe | footprint
                                                  | ((glossy.extent.z & 4u) != 0u ? kGlossyResidualSky : 0u))
                                               : roughFlags,
                                        3u);
            HybridRayResult hit = GlossyTraceSurface(origin, direction);
            if (hit.hit)
            {
                geometry = hitPayload.reflectedGeometry;
                distance = length(hit.position - guide.position);
#    ifdef GLOSSY_RAY_QUERY
                vec3     primaryRadiance;
                RayLayer first      = ReadRayLayer(hit, direction, seed, primaryRadiance);
                value.rgb           = hitGain * primaryRadiance;
                uvec2 deferredLobe  = hitPayload.reflectedLobe;
                if (first.crossing != 0u && (hitGain > 0.0 || skyScale > 0.0))
                {
                    rayShading.y &= ~kGlossyReturnLobe;
                    float opticalLod = mirror ? guide.roughness * float(textureQueryLevels(coneEnvironmentMap) - 1) : skyLod;
                    value.rgb        = hitGain * primaryRadiance
                                     + TransmittedHitRadiance(first, direction, distance, seed, hitGain, skyScale, opticalLod,
                                                              !mirror && residualSky);
                }
#    else
                value.rgb          = hitGain * hitPayload.radiance;
                uvec2 deferredLobe = hitPayload.reflectedLobe;
                if (hitPayload.continuation != 0u && (hitGain > 0.0 || skyScale > 0.0))
                {
                    rayShading.y &= ~kGlossyReturnLobe;
                    vec3     primaryRadiance;
                    RayLayer first      = ReadRayLayer(hit, direction, seed, primaryRadiance);
                    float    opticalLod = mirror ? guide.roughness * float(textureQueryLevels(coneEnvironmentMap) - 1) : skyLod;
                    value.rgb = hitGain * primaryRadiance
                              + TransmittedHitRadiance(first, direction, distance, seed, hitGain, skyScale, opticalLod,
                                                       !mirror && residualSky);
                }
#    endif
                else if (hitGain > 0.0)
                {
                    vec3 diffuseResponse = hitPayload.continuationTransmittance;
                    if ((deferredLobe.y & 0x00ffffffu) != 0u)
                    {
                        value.rgb += hitGain
                                   * (mirror ? GlossyReflectedScene(hit, direction, deferredLobe, seed, skyScale, vec3(0))
                                             : GlossyReflectedRough(hit, direction, deferredLobe, seed, skyScale,
                                                                    guide.roughness, residualSky));
                    }
                    if (mirror && any(greaterThan(diffuseResponse, vec3(0))))
                    {
                        value.rgb +=
                            hitGain * GlossyReflectedScene(hit, direction, deferredLobe, seed, skyScale, diffuseResponse);
                    }
                }
            }
            else if (hit.valid)
            {
                value.rgb = mirror ? vec3(0) : GlossyEscapedSky(direction, skyLod, residualSky, skyScale);
                value.a   = 1.0;
            }
        }
#endif
    }
    return value;
}
#if !defined(HYBRID_FIELD_TRAVERSAL) && !defined(GLOSSY_TRACE_UNCOVERED)
// The center cone integrates analytic highlights. The GGX ray supplies the remaining incident radiance.
vec3 GlossyDirectLighting(GIDenoiseGuide guide, vec3 view, float anisotropy, bool residualSky, out float directDistance)
{
    vec3 direct    = vec3(0);
    directDistance = -1.0;
    if (GlossyHasReflectedLights() && gi.volume.w > 0.0 && (gi.lighting.x > 0.0 || (residualSky && gi.lighting.y > 0.0))
        && dot(guide.geometric, guide.geometric) > 0.0)
    {
        directDistance      = 0.0;
        vec3  direction     = HybridClampReflectionDirection(reflect(-view, guide.normal), guide.geometric);
        vec3  origin        = HybridTraceOrigin(guide.position, guide.geometric, 0.0);
        float effRough      = GlossyEffectiveRoughness(guide.roughness, anisotropy);
        uint  footprint     = packUnorm4x8(vec4(0, 0, effRough, 0));
        rayShading          = uvec3(0u, kGlossyDirectCone | (residualSky ? kGlossyResidualSky : 0u) | footprint, 3u);
        HybridRayResult hit = GlossyTraceSurface(origin, direction);
        if (hit.hit)
        {
            directDistance = length(hit.position - origin);
            vec3     surface;
            RayLayer layer = ReadRayLayer(hit, direction, 0u, surface);
            if (layer.crossing != 0u)
            {
                surface += TransmittedHitRadiance(layer, direction, directDistance, 0u, 1.0, 0.0, 0.0, false);
            }
            direct = surface * gi.volume.w;
        }
    }
    return direct;
}
#endif
#ifdef GLOSSY_TRACE_UNCOVERED
layout(set = 1, binding = 90, rgba16f) uniform image2D probeSpecular;
#    if !defined(HYBRID_FIELD_TRAVERSAL) && !defined(GLOSSY_UNCOVERED_NO_EDGES)
#        include "glossy_reflection_edges.glsl"
#    endif
#endif
#ifdef GLOSSY_TRACE_EDGE_SHADE
struct GlossyEdgeShadeItem
{
    vec4  posRough;
    uvec4 meta;
    uvec4 hit;
};
layout(std430, set = 1, binding = 172) readonly buffer GlossyEdgeShadeItems
{
    GlossyEdgeShadeItem edgeShadeItems[];
};
layout(std430, set = 1, binding = 173) writeonly buffer GlossyEdgeShadeOut
{
    vec4 edgeShadeOut[];
};
layout(std430, set = 1, binding = 176) readonly buffer GlossyEdgeBounceArgs
{
    uvec4 edgeBounceArgs;
};
layout(std430, set = 1, binding = 177) readonly buffer GlossyEdgeBounceList
{
    uint edgeBounceList[];
};
vec3 GlossyUnpackRGBE(uint packed)
{
    vec3 value = vec3(0.0);
    if (packed != 0u)
    {
        int   e     = int(packed >> 24u) - 128;
        float scale = exp2(float(e)) / 255.0;
        value       = vec3(float(packed & 0xffu), float((packed >> 8u) & 0xffu), float((packed >> 16u) & 0xffu)) * scale;
    }
    return value;
}
#endif
void main()
{
#ifdef GLOSSY_TRACE_EDGE_SHADE
    uint bSlot = gl_LaunchIDEXT.y * 256u + gl_LaunchIDEXT.x;
    if (bSlot >= min(edgeBounceArgs.w, uint(edgeBounceList.length())))
    {
        return;
    }
    uint                slot  = edgeBounceList[bSlot];
    GlossyEdgeShadeItem item  = edgeShadeItems[slot];
    uvec2               p     = uvec2(item.meta.x & 0x3fffu, (item.meta.x >> 14u) & 0x3fffu);
    uint                cov   = (item.meta.x >> 28u) + 1u;
    GIDenoiseGuide      guide = GIDenoiseGuide(item.posRough.xyz, DecodeGBufferNormal(unpackUnorm2x16(item.meta.y)),
                                               DecodeGBufferNormal(unpackUnorm2x16(item.meta.z)), 1u, item.posRough.w);
    vec3                dir   = reflect(-DenoiseView(guide.position), guide.normal);
    uint                seed  = HybridHash(HybridMorton(p));
    float               distance;
    uvec2               unusedGeom;
    vec4                value = GlossyTraceRay(guide, dir, seed, true, false, false, distance, unusedGeom, 0.0, 0.0);
    float               sky   = sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y;
    vec3                cSky  = GlossyUnpackRGBE(item.meta.w);
    value.rgb                += value.a * sky * (MaterialEnvironment(dir, guide.roughness) - cSky);
    edgeShadeOut[slot]        = (0.25 * float(cov)) * value;
#elif defined(GLOSSY_TRACE_UNCOVERED)
    ivec2 p;
    if (glossy.projection.z > 0.5)
    {
#    if defined(HYBRID_FIELD_TRAVERSAL) || defined(GLOSSY_RAY_QUERY)
        uint slot = gl_WorkGroupID.x * 64u + gl_LocalInvocationIndex;
#    else
        uint slot = gl_LaunchIDEXT.y * 256u + gl_LaunchIDEXT.x;
#    endif
        if (slot >= glossyUncoveredArgs.w)
        {
            return;
        }
        uint packed = glossyUncoveredPixels[slot];
        p           = ivec2(int(packed & 0xffffu), int(packed >> 16u));
    }
    else
    {
#    if defined(HYBRID_FIELD_TRAVERSAL) || defined(GLOSSY_RAY_QUERY)
        p = ivec2(gl_GlobalInvocationID.xy);
#    else
        p = ivec2(gl_LaunchIDEXT.xy);
#    endif
    }
    if (all(lessThan(p, imageSize(probeSpecular))))
    {
        vec4  stored = imageLoad(probeSpecular, p);
        float marker = stored.a;
        if (marker >= 0.0)
        {
            return;
        }
        bool           edgeResolve = marker == kGlossyEdgeResolve;
        GIDenoiseGuide guide       = GlossyGuide(p);
        vec3           tangent;
        vec3           bitangent;
        float          aniso = DecodeGBufferAnisotropy(texelFetch(receiverRoughness, p, 0), guide.normal, tangent, bitangent);
        // Uncovered receivers use their own direction and a stable endpoint sample.
        vec3 view      = DenoiseView(guide.position);
        bool mirror    = aniso <= 0.0 && guide.roughness < glossy.control.w;
        vec3 direction = reflect(-view, guide.normal);
        if (aniso > 0.0)
        {
            float ab = max(guide.roughness * guide.roughness, 0.0016);
            float at = mix(ab, 1.0, aniso * aniso);
            direction =
                HybridAnisoSpecularDirection(guide.normal, tangent, bitangent, view, vec2(at, ab), uvec2(p), 0u, 0x91ac7u);
        }
        uint  seed = HybridHash(HybridMorton(uvec2(p)));
        float distance;
        uvec2 geometry;
        vec4  value;
#    if defined(HYBRID_FIELD_TRAVERSAL) || defined(GLOSSY_UNCOVERED_NO_EDGES)
        value = GlossyTraceRay(guide, direction, seed, mirror, false, aniso <= 0.0, distance, geometry, 0.0, 0.0);
#    else
        value = edgeResolve ? GlossyPixelMirror(p, guide, seed)
                            : GlossyTraceRay(guide, direction, seed, mirror, false, aniso <= 0.0, distance, geometry, 0.0, 0.0);
#    endif
        if (aniso > 0.0)
        {
            value.a = 0.0;
        }
        else if (!mirror && gi.lighting.y != 0.0)
        {
            vec3 environment  = MaterialEnvironment(direction, clamp(guide.roughness, 0.04, 1.0));
            value.rgb        -= value.a * environment * (sceneUbo.environment.x * sceneUbo.environment.z);
        }
        imageStore(probeSpecular, p, value);
    }
#else
#    if defined(GLOSSY_TRACE_BOUNCE)
    uint slot = gl_LaunchIDEXT.y * 256u + gl_LaunchIDEXT.x;
    if (slot >= glossyBounceArgs.w)
    {
        return;
    }
    uint  packed = glossyBounceList[slot];
    ivec2 p      = ivec2(int(packed & 0xffffu), int(packed >> 16u));
#    elif defined(GLOSSY_RAY_QUERY)
    // Group each 16x8 tile into four 32-lane parity warps so rough-stride (even, even) cells
    // run at 100% SIMD utilization in warp 0 while warps 1..3 exit immediately on rough walls.
    uint  warpId   = gl_LocalInvocationIndex >> 5u;
    uint  warpLane = gl_LocalInvocationIndex & 31u;
    uvec2 localPos = uvec2((warpLane & 7u) * 2u + (warpId & 1u), (warpLane >> 3u) * 2u + (warpId >> 1u));
    ivec2 p        = ivec2(gl_WorkGroupID.xy * uvec2(16u, 8u) + localPos);
#    elif defined(HYBRID_FIELD_TRAVERSAL)
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
#    else
    ivec2 p = ivec2(gl_LaunchIDEXT.xy);
#    endif
    if (GlossyInView(p))
    {
        ivec2          pixel = GlossyPixel(p);
        GIDenoiseGuide guide = GlossyGuide(pixel);
        vec3           tangent;
        vec3           bitangent;
        float aniso    = DecodeGBufferAnisotropy(texelFetch(receiverRoughness, pixel, 0), guide.normal, tangent, bitangent);
        vec4  value    = vec4(0, 0, 0, 1);
        float distance = 0.0;
        float directDistance = -1.0;
        uvec2 geometry       = uvec2(~0u);
        vec3  glint          = vec3(0);
        bool  mirror         = aniso <= 0.0 && guide.roughness < glossy.control.w;
        bool  regular        = GlossyReceiver(guide, aniso);
        if (regular || GlossyProbeSample(p, guide, aniso))
        {
            vec3 view        = DenoiseView(guide.position);
            bool residualSky = (glossy.extent.z & 4u) != 0u;
            uint sequence    = hybrid.sampling.x;
            vec3 direction;
            if (mirror)
            {
                direction = reflect(-view, guide.normal);
            }
            else if (aniso > 0.0)
            {
                float ab  = max(guide.roughness * guide.roughness, 0.0016);
                float at  = mix(ab, 1.0, aniso * aniso);
                direction = HybridAnisoSpecularDirection(guide.normal, tangent, bitangent, view, vec2(at, ab), uvec2(p),
                                                         sequence, 0x91ac7u);
            }
            else
            {
                direction = HybridSpecularDirection(guide.normal, view, guide.roughness, uvec2(p), sequence, 0x91ac7u);
            }
            uint  seed = HybridHash(HybridMorton(uvec2(p)) ^ HybridHash(sequence));
            float hitDistance;
            uvec2 hitGeometry;
            float pairedRoughness = regular && !mirror ? GlossyEffectiveRoughness(guide.roughness, aniso) : 0.0;
            float sampleRough     = mirror ? 0.0 : GlossyObservationRoughness(guide, direction, aniso, tangent, bitangent);
            value                 = GlossyTraceRay(guide, direction, seed, mirror, residualSky, false, hitDistance, hitGeometry,
                                                   pairedRoughness, sampleRough);
            if (mirror)
            {
                geometry = hitGeometry;
            }
            distance = max(hitDistance, 0.0);
#    ifndef HYBRID_FIELD_TRAVERSAL
            if (!mirror && regular)
            {
                glint = GlossyDirectLighting(guide, view, aniso, residualSky, directDistance);
            }
#    endif
        }
        uint  index                = GlossyIndex(p);
        float packedDistance       = uintBitsToFloat(packHalf2x16(vec2(min(distance, 65000.0), min(directDistance, 65000.0))));
        glossyRaw[index * 2u]      = value;
        glossyRaw[index * 2u + 1u] = mirror ? vec4(distance, 0, uintBitsToFloat(geometry)) : vec4(packedDistance, glint);
    }
#endif
}
