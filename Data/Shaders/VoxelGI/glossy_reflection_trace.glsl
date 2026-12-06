#ifndef GLOSSY_TRACE_UNCOVERED
#    define GLOSSY_RAW_WRITE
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
vec4 GlossyTraceRay(GIDenoiseGuide guide, vec3 direction, uint seed, bool mirror, bool residualSky, out float distance)
{
    vec4 value = vec4(0);
    distance   = -1.0;
    if (dot(direction, guide.geometric) > 0.0)
    {
        float hitGain  = hybrid.reflection.x != 0u ? gi.volume.w : 0.0;
        float skyScale = sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y;
#ifdef GLOSSY_TRACE_UNCOVERED
        float skyLod  = mirror ? 0.0 : clamp(guide.roughness, 0.04, 1.0) * float(textureQueryLevels(coneEnvironmentMap) - 1);
        bool closest = hybrid.reflection.x != 0u;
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
            vec3 origin         = HybridTraceOrigin(guide.position, guide.geometric, 0.0);
            rayShading          = uvec3(seed, mirror ? 4u : 0u, 3u);
            HybridRayResult hit = HardwareTraceRay(origin, direction, 1e20, true);
            if (hit.hit)
            {
                distance  = length(hit.position - guide.position);
                value.rgb = hitGain * hitPayload.radiance;
                if (hitPayload.continuation != 0u && (hitGain > 0.0 || skyScale > 0.0))
                {
                    vec3     primaryRadiance;
                    RayLayer first = ReadRayLayer(hit, direction, seed, primaryRadiance);
                    value.rgb      = hitGain * primaryRadiance
                                   + TransmittedHitRadiance(first, direction, distance, seed, hitGain, skyScale, skyLod,
                                                            !mirror && residualSky);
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
#ifdef GLOSSY_TRACE_UNCOVERED
layout(set = 1, binding = 90, rgba16f) uniform image2D probeSpecular;
#endif
void main()
{
#ifdef HYBRID_FIELD_TRAVERSAL
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
#else
    ivec2 p = ivec2(gl_LaunchIDEXT.xy);
#endif
#ifdef GLOSSY_TRACE_UNCOVERED
    if (all(lessThan(p, imageSize(probeSpecular))) && imageLoad(probeSpecular, p).a < 0.0)
    {
        GIDenoiseGuide guide = DenoiseGuide(p);
        // There is no filtered history for this receiver. Use its mirror direction
        // and a stable endpoint sample so a stationary edge stays stationary.
        vec3  direction = reflect(-DenoiseView(guide.position), guide.normal);
        bool  mirror    = guide.roughness < glossy.control.w;
        float distance;
        vec4  value = GlossyTraceRay(guide, direction, HybridHash(HybridMorton(uvec2(p))), mirror, false, distance);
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
                value    += GlossyTraceRay(guide, direction, seed, mirror, residualSky, hitDistance);
                distance += max(hitDistance, 0.0);
                hits     += float(hitDistance >= 0.0);
            }
            // Each GGX sample carries an equal share of the estimate.
            value    /= float(samples);
            distance /= max(hits, 1.0);
        }
        uint index                 = GlossyIndex(p);
        glossyRaw[index * 2u]      = value;
        glossyRaw[index * 2u + 1u] = vec4(distance, 0, 0, 0);
    }
#endif
}
