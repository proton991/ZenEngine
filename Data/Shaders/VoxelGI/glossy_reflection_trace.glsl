#ifndef GLOSSY_TRACE_UNCOVERED
#    define GLOSSY_RAW_WRITE
#elif !defined(HYBRID_FIELD_TRAVERSAL)
#    define GLOSSY_RAW_READ
#endif
#include "glossy_reflection.glsl"
#ifdef HYBRID_FIELD_TRAVERSAL
#    define NATIVE_FIELD_ENDPOINT
#    define HYBRID_NO_GUIDE
#    include "native_field.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
#else
#    include "hybrid_provider.glsl"
#endif
layout(set = 1, binding = 7) uniform samplerCube coneEnvironmentMap;
#include "hybrid_environment_specular.glsl"
#ifndef HYBRID_FIELD_TRAVERSAL
#    include "environment_sampling.glsl"
#    include "ray_layer_transport.glsl"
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
vec3 GlossyReflectedScene(HybridRayResult surface, vec3 incoming, uvec2 packedLobe, uint seed, float skyScale)
{
    vec4  lobe   = unpackUnorm4x8(packedLobe.y);
    vec3  normal = DecodeGBufferNormal(unpackUnorm2x16(packedLobe.x));
    vec3  origin = HybridTraceOrigin(surface.position, surface.normal, 0.0);
    bool  sharp  = lobe.a < glossy.control.w;
    uint  count  = sharp ? 1u : 4u;
    vec3  sum = vec3(0), openSky = vec3(0), totalSky = vec3(0);
    float openCount = 0.0;
    rayShading.y    = kGlossyMirrorEndpoint;
    for (uint i = 0u; i < count; ++i)
    {
        // A common angular quadrature keeps the second bounce coherent across mirror pixels.
        vec3 direction =
            sharp ? reflect(incoming, normal) : HybridSpecularDirection(normal, -incoming, lobe.a, uvec2(0), i, 0x75cd1u);
        vec3 skySample  = GlossyEscapedSky(direction, 0.0, false, skyScale);
        totalSky       += skySample;
        if (dot(surface.normal, direction) > 0.0)
        {
            HybridRayResult hit = HardwareTraceRay(origin, direction, 1e20, true);
            if (hit.hit)
            {
                vec3     endpoint;
                RayLayer layer = ReadRayLayer(hit, direction, seed, endpoint);
                if (layer.crossing != 0u)
                {
                    endpoint += TransmittedHitRadiance(layer, direction, length(hit.position - origin), seed, 1.0, skyScale,
                                                       0.0, false);
                }
                sum += endpoint;
            }
            else if (hit.valid)
            {
                openSky   += skySample;
                openCount += 1.0;
            }
        }
    }
    // Preserve the preintegrated GGX sky when the lobe is open. Use the samples only for
    // visibility and intercepted surface radiance, including the light from an opaque floor.
    vec3 sky        = MaterialEnvironment(reflect(incoming, normal), lobe.a) * skyScale;
    vec3 visibility = mix(vec3(openCount / float(count)), openSky / max(totalSky, vec3(1e-20)), greaterThan(totalSky, vec3(0)));
    return lobe.rgb * (sum / float(count) + sky * visibility);
}
#endif
vec4 GlossyTraceRay(GIDenoiseGuide guide,
                    vec3           direction,
                    uint           seed,
                    bool           mirror,
                    bool           residualSky,
                    out float      distance,
                    out uvec2      geometry)
{
    vec4 value = vec4(0);
    distance   = -1.0;
    geometry   = uvec2(~0u);
    if (dot(direction, guide.geometric) > 0.0)
    {
        float hitGain  = hybrid.reflection.x != 0u ? gi.volume.w : 0.0;
        float skyScale = sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y;
#ifdef GLOSSY_TRACE_UNCOVERED
        float skyLod  = mirror ? 0.0 : clamp(guide.roughness, 0.04, 1.0) * float(textureQueryLevels(coneEnvironmentMap) - 1);
        bool  closest = hybrid.reflection.x != 0u;
#else
        // The sampled GGX directions already integrate the lobe.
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
            vec3 origin    = HybridTraceOrigin(guide.position, guide.geometric, 0.0);
            uint footprint = mirror ? 0u : packUnorm4x8(vec4(0, 0, guide.roughness, 0));
            rayShading =
                uvec3(seed, mirror ? (kGlossyMirrorEndpoint | kGlossyReturnLobe) : (kGlossySampledRough | footprint), 3u);
            HybridRayResult hit = HardwareTraceRay(origin, direction, 1e20, true);
            if (hit.hit)
            {
                geometry  = hitPayload.reflectedGeometry;
                distance  = length(hit.position - guide.position);
                value.rgb = hitGain * hitPayload.radiance;
                if (hitPayload.continuation != 0u && (hitGain > 0.0 || skyScale > 0.0))
                {
                    rayShading.y &= ~kGlossyReturnLobe;
                    vec3     primaryRadiance;
                    RayLayer first = ReadRayLayer(hit, direction, seed, primaryRadiance);
                    value.rgb      = hitGain * primaryRadiance
                                   + TransmittedHitRadiance(first, direction, distance, seed, hitGain, skyScale, skyLod,
                                                            !mirror && residualSky);
                }
                else if (mirror && hitGain > 0.0 && (hitPayload.reflectedLobe.y & 0x00ffffffu) != 0u)
                {
                    value.rgb += hitGain * GlossyReflectedScene(hit, direction, hitPayload.reflectedLobe, seed, skyScale);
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
#ifndef HYBRID_FIELD_TRAVERSAL
// A point light can occupy a tiny fraction of a rough reflection after another glossy hit.
// Integrate the analytic specular term over the receiver lobe independently of the temporal estimate.
vec3 GlossyDirectLighting(GIDenoiseGuide guide, vec3 view)
{
    vec3 direct = vec3(0);
    if (GlossyHasReflectedLights() && gi.lighting.x > 0.0 && gi.volume.w > 0.0)
    {
        vec3 origin = HybridTraceOrigin(guide.position, guide.geometric, 0.0);
        // Four overlapping cones cover nearby changes of reflector and shadow visibility.
        // GGX slope width is roughness squared. Divide its squared width equally
        // between the four angular offsets and their filtered secondary highlights.
        float roughness = guide.roughness * sqrt(sqrt(0.5));
        uint  footprint = packUnorm4x8(vec4(0, 0, roughness, 0));
        float total     = 0.0;
        for (uint i = 0u; i < 4u; ++i)
        {
            vec2  u          = vec2(.5, (float(i) + .5) * .25);
            vec3  direction  = HybridGGXSample(guide.normal, view, roughness, u);
            float weight     = HybridSmithG1(dot(guide.normal, direction), guide.roughness * guide.roughness);
            total           += weight;
            if (weight > 0.0 && dot(direction, guide.geometric) > 0.0)
            {
                rayShading          = uvec3(0u, kGlossyDirectCone | footprint, 3u);
                HybridRayResult hit = HardwareTraceRay(origin, direction, 1e20, true);
                if (hit.hit)
                {
                    vec3     surface;
                    RayLayer layer = ReadRayLayer(hit, direction, 0u, surface);
                    if (layer.crossing != 0u)
                    {
                        surface +=
                            TransmittedHitRadiance(layer, direction, length(hit.position - origin), 0u, 1.0, 0.0, 0.0, false);
                    }
                    direct += weight * surface;
                }
            }
        }
        direct *= gi.volume.w / max(total, 1e-20);
    }
    return direct;
}
#endif
#ifdef GLOSSY_TRACE_UNCOVERED
#    ifdef GLOSSY_UNCOVERED_INDIRECT
layout(set = 1, binding = 90, rgba16f) writeonly uniform image2D probeSpecular;
layout(std430, set = 1, binding = 144) readonly buffer GlossyUncoveredPixels
{
    uint glossyUncoveredPixels[];
};
#    else
layout(set = 1, binding = 90, rgba16f) uniform image2D probeSpecular;
#    endif
#    ifndef HYBRID_FIELD_TRAVERSAL
#        include "glossy_reflection_edges.glsl"
#    endif
#endif
void main()
{
#ifdef GLOSSY_UNCOVERED_INDIRECT
    uint  entry       = glossyUncoveredPixels[gl_LaunchIDEXT.x];
    ivec2 p           = ivec2(entry & 0x7fffu, (entry >> 15u) & 0x7fffu);
    bool  edgeResolve = (entry & (1u << 30u)) != 0u;
#elif defined(HYBRID_FIELD_TRAVERSAL)
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
#else
    ivec2 p = ivec2(gl_LaunchIDEXT.xy);
#endif
#ifdef GLOSSY_TRACE_UNCOVERED
#    ifndef GLOSSY_UNCOVERED_INDIRECT
    if (all(lessThan(p, imageSize(probeSpecular))))
    {
        float marker = imageLoad(probeSpecular, p).a;
        if (marker >= 0.0)
        {
            return;
        }
        bool edgeResolve = marker == kGlossyEdgeResolve;
#    else
    {
#    endif
        GIDenoiseGuide guide = DenoiseGuide(p);
        // Uncovered receivers use their own direction and a stable endpoint sample.
        vec3  view      = DenoiseView(guide.position);
        vec3  direction = reflect(-view, guide.normal);
        bool  mirror    = guide.roughness < glossy.control.w;
        uint  seed      = HybridHash(HybridMorton(uvec2(p)));
        float distance;
        uvec2 geometry;
#    ifdef HYBRID_FIELD_TRAVERSAL
        vec4 value = GlossyTraceRay(guide, direction, seed, mirror, false, distance, geometry);
#    else
        vec4 value = edgeResolve ? GlossyPixelMirror(p, guide, seed)
                                 : GlossyTraceRay(guide, direction, seed, mirror, false, distance, geometry);
        if (!mirror)
        {
            value.rgb += GlossyDirectLighting(guide, view);
        }
#    endif
        if (!mirror && gi.lighting.y != 0.0)
        {
            vec3 environment  = MaterialEnvironment(direction, clamp(guide.roughness, 0.04, 1.0));
            value.rgb        -= value.a * environment * (sceneUbo.environment.x * sceneUbo.environment.z);
        }
        imageStore(probeSpecular, p, value);
    }
#else
    if (GlossyInView(p))
    {
        GIDenoiseGuide guide    = DenoiseGuide(GlossyPixel(p));
        vec4           value    = vec4(0, 0, 0, 1);
        float          distance = 0.0;
        uvec2          geometry = uvec2(~0u);
        vec3           glint    = vec3(0);
        if (GlossyReceiver(guide))
        {
            vec3  view        = DenoiseView(guide.position);
            bool  mirror      = guide.roughness < glossy.control.w;
            bool  residualSky = (glossy.extent.z & 4u) != 0u;
            uint  samples     = mirror ? 1u : 3u;
            float hits        = 0.0;
            value             = vec4(0);
            for (uint sampleIndex = 0u; sampleIndex < samples; ++sampleIndex)
            {
                uint sequence  = mirror ? hybrid.sampling.x : hybrid.sampling.x * samples + sampleIndex;
                vec3 direction = mirror
                                   ? reflect(-view, guide.normal)
                                   : HybridSpecularDirection(guide.normal, view, guide.roughness, uvec2(p), sequence, 0x91ac7u);
                uint seed      = HybridHash(HybridMorton(uvec2(p)) ^ HybridHash(sequence));
                float hitDistance;
                uvec2 hitGeometry;
                value += GlossyTraceRay(guide, direction, seed, mirror, residualSky, hitDistance, hitGeometry);
                if (mirror)
                {
                    geometry = hitGeometry;
                }
                distance += max(hitDistance, 0.0);
                hits     += float(hitDistance >= 0.0);
            }
#    ifndef HYBRID_FIELD_TRAVERSAL
            if (!mirror)
            {
                glint = GlossyDirectLighting(guide, view);
            }
#    endif
            // Each GGX sample carries an equal share of the estimate.
            value    /= float(samples);
            distance /= max(hits, 1.0);
        }
        uint index            = GlossyIndex(p);
        glossyRaw[index * 2u] = value;
        glossyRaw[index * 2u + 1u] =
            guide.roughness < glossy.control.w ? vec4(distance, 0, uintBitsToFloat(geometry)) : vec4(distance, glint);
    }
#endif
}
