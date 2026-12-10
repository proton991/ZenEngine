#define GLOSSY_HISTORY_WRITE
#define GLOSSY_RAW_READ
#define GLOSSY_TILE_MASK_WRITE
#include "glossy_reflection.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
shared uint sTileGlossy;

void GlossySampleReprojection(vec4           clip,
                              GIDenoiseGuide guide,
                              float          aniso,
                              bool           mirror,
                              bool           virtualMode,
                              vec3           virtualPosition,
                              float          distance,
                              out vec4       slow,
                              out vec4       fast,
                              out vec4       moments,
                              out float      weight)
{
    slow    = vec4(0);
    fast    = vec4(0);
    moments = vec4(0);
    weight  = 0.0;
    if (clip.w > 0.0)
    {
        vec2  oldPixel    = GlossyCoordinate((clip.xy / max(clip.w, 1e-20) * .5 + .5) * vec2(hybrid.resolution.xy) - .5);
        bool  roughSample = aniso == 0.0 && guide.roughness >= glossy.control.z;
        int   stride      = roughSample ? kRoughProbeSampleStride : 1;
        oldPixel         /= float(stride);
        ivec2 base        = ivec2(floor(oldPixel));
        vec2  fraction    = fract(oldPixel);
        vec4  wx          = CatmullRomWeights(fraction.x);
        vec4  wy          = CatmullRomWeights(fraction.y);
        vec3  cubicSlow   = vec3(0);
        vec3  cubicFast   = vec3(0);
        vec3  slowMin     = vec3(1e20);
        vec3  slowMax     = vec3(-1e20);
        vec3  fastMin     = vec3(1e20);
        vec3  fastMax     = vec3(-1e20);
        float cubicWeight = 0.0;
        bool  cubicValid  = true;
        for (int y = -1; y <= 2; ++y)
        {
            for (int x = -1; x <= 2; ++x)
            {
                if ((x == -1 || x == 2) && (y == -1 || y == 2))
                {
                    continue;
                }
                ivec2 q = (base + ivec2(x, y)) * stride;
                if (GlossyInView(q))
                {
                    GlossyHistory  old       = glossyPrevious[GlossyIndex(q)];
                    GIDenoiseGuide oldGuide  = GlossyHistoryGuide(old, roughSample);
                    float          oldAniso  = GlossyHistoryAnisotropy(old);
                    bool           oldMirror = oldAniso <= 0.0 && oldGuide.roughness < glossy.control.w;
                    bool           valid     = false;
                    if (old.moments.z > 0.0 && mirror == oldMirror)
                    {
                        if (mirror || virtualMode)
                        {
                            valid = (aniso > 0.0) == (oldAniso > 0.0) && abs(aniso - oldAniso) <= 0.15
                                 && DenoiseHistoryRejection(guide, oldGuide, true) == 0.0;
                        }
                        else
                        {
                            valid = GlossyRoughHistoryCompatible(guide, aniso, oldGuide, oldAniso);
                        }
                    }
                    if (valid && virtualMode)
                    {
                        vec3 oldView = normalize(hybrid.previousViewPosition.w < .5
                                                     ? hybrid.previousViewDirection.xyz
                                                     : hybrid.previousViewPosition.xyz - oldGuide.position);
                        valid = old.moments.y > 0.0
                             && length(oldGuide.position - oldView * old.moments.y - virtualPosition)
                                    <= max(.005, .1 * distance);
                    }
                    if (x >= 0 && x <= 1 && y >= 0 && y <= 1)
                    {
                        vec2  w            = mix(vec2(1) - fraction, fraction, vec2(x, y));
                        float contribution = valid ? w.x * w.y : 0.0;
                        slow              += old.slow * contribution;
                        fast              += old.fast * contribution;
                        moments           += old.moments * contribution;
                        weight            += contribution;
                        if (valid)
                        {
                            slowMin = min(slowMin, old.slow.rgb);
                            slowMax = max(slowMax, old.slow.rgb);
                            fastMin = min(fastMin, old.fast.rgb);
                            fastMax = max(fastMax, old.fast.rgb);
                        }
                    }
                    cubicValid   = cubicValid && valid;
                    float w      = wx[x + 1] * wy[y + 1];
                    cubicSlow   += old.slow.rgb * w;
                    cubicFast   += old.fast.rgb * w;
                    cubicWeight += w;
                }
                else
                {
                    cubicValid = false;
                }
            }
        }
        if (cubicValid && weight >= .01 && cubicWeight > .01)
        {
            // Preserve moments, age and visibility's positive bilinear footprint while clamping
            // Catmull-Rom against overshoot ringing on curved or high-contrast reflections.
            slow.rgb = clamp(cubicSlow / cubicWeight, max(slowMin, vec3(0)), max(slowMax, vec3(0))) * weight;
            fast.rgb = clamp(cubicFast / cubicWeight, max(fastMin, vec3(0)), max(fastMax, vec3(0))) * weight;
        }
        // Repeated subpixel reprojection spreads reflected edges. Keep long histories
        // on exact texel hits and replace interpolated history more quickly.
        vec2 interpolation  = fraction * (1.0 - fraction);
        moments.z          *= 1.0 - .25 * max(interpolation.x, interpolation.y);
    }
}

vec3 GlossyReflectionMismatch(GIDenoiseGuide point, vec3 reflected, vec3 target, float distance)
{
    vec3 view = normalize(hybrid.previousViewPosition.w < .5 ? hybrid.previousViewDirection.xyz
                                                             : hybrid.previousViewPosition.xyz - point.position);
    return reflect(-view, point.normal) - (distance > 0.0 ? normalize(target - point.position) : reflected);
}

// Find the point on the previous frame's receiver whose central ray sees the same reflected
// point (or sky direction). Spatial derivatives include the change in normal across a curved mesh.
bool GlossyReflectionCorrespondence(ivec2 p, inout GIDenoiseGuide point, vec3 view, float distance, out float motion)
{
    ivec2 dx    = ivec2(p.x + 1 < int(glossy.extent.x) ? 1 : -1, 0);
    ivec2 dy    = ivec2(0, p.y + 1 < int(glossy.extent.y) ? 1 : -1);
    bool  valid = false;
    motion      = 0.0;
    if (GlossyInView(p + dx) && GlossyInView(p + dy))
    {
        GIDenoiseGuide gx     = GlossyGuide(GlossyPixel(p + dx));
        GIDenoiseGuide gy     = GlossyGuide(GlossyPixel(p + dy));
        bool           curved = point.normal != gx.normal || point.normal != gy.normal;
        if (DenoiseSurfaceWeight(point, gx) > 0.0 && DenoiseSurfaceWeight(point, gy) > 0.0)
        {
            vec3  reflected = reflect(-view, point.normal);
            vec3  target    = point.position + reflected * distance;
            vec3  error     = GlossyReflectionMismatch(point, reflected, target, distance);
            vec3  jx        = GlossyReflectionMismatch(gx, reflected, target, distance) - error;
            vec3  jy        = GlossyReflectionMismatch(gy, reflected, target, distance) - error;
            float xx = dot(jx, jx), xy = dot(jx, jy), yy = dot(jy, jy);
            float det = xx * yy - xy * xy;
            if (det > max(1e-20, 1e-4 * xx * yy))
            {
                vec2           delta     = mat2(yy, -xy, -xy, xx) * vec2(dot(jx, -error), dot(jy, -error)) / det;
                GIDenoiseGuide previous  = point;
                previous.position       += delta.x * (gx.position - point.position) + delta.y * (gy.position - point.position);
                previous.normal =
                    normalize(point.normal + delta.x * (gx.normal - point.normal) + delta.y * (gy.normal - point.normal));
                vec3 remaining = GlossyReflectionMismatch(previous, reflected, target, distance);
                valid          = dot(remaining, remaining) < dot(error, error);
                if (valid)
                {
                    motion = length(delta);
                    valid  = curved;
                    if (curved)
                    {
                        point = previous;
                    }
                }
            }
        }
    }
    return valid;
}

void main()
{
    if (gl_LocalInvocationIndex == 0u)
    {
        sTileGlossy = 0u;
    }
    barrier();
    ivec2 p             = ivec2(gl_GlobalInvocationID.xy);
    bool  cellHasGlossy = false;
    if (GlossyInView(p))
    {
        if (hybrid.rejection.y > 0.0)
        {
            vec2  gatherUv   = (vec2(p * ZEN_GLOSSY_RECEIVER_SPACING) + 1.0) / vec2(hybrid.resolution.xy);
            uvec4 ids        = textureGather(receiverSurface, gatherUv, 1);
            vec4  rough4     = textureGather(receiverRoughness, gatherUv, 1);
            vec4  coatAniso4 = textureGather(receiverRoughness, gatherUv, 2);
            cellHasGlossy =
                (ids.x != 0u && (rough4.x < glossy.control.z || (coatAniso4.x > (0.5 / 255.0) && coatAniso4.x < (254.5 / 255.0))))
                || (ids.y != 0u && (rough4.y < glossy.control.z || (coatAniso4.y > (0.5 / 255.0) && coatAniso4.y < (254.5 / 255.0))))
                || (ids.z != 0u && (rough4.z < glossy.control.z || (coatAniso4.z > (0.5 / 255.0) && coatAniso4.z < (254.5 / 255.0))))
                || (ids.w != 0u && (rough4.w < glossy.control.z || (coatAniso4.w > (0.5 / 255.0) && coatAniso4.w < (254.5 / 255.0))));
        }
        uint           index  = GlossyIndex(p);
        ivec2          pixel  = GlossyPixel(p);
        GIDenoiseGuide guide  = GlossyGuide(pixel);
        float          aniso  = DecodeGBufferAnisotropyStrength(texelFetch(receiverRoughness, pixel, 0));
        bool           mirror = aniso <= 0.0 && guide.roughness < glossy.control.w;
        GlossyHistory  result = GlossyEmpty();
        bool roughSample = GlossyProbeSample(p, guide, aniso);
        if (GlossyReceiver(guide, aniso) || roughSample)
        {
            vec4  current  = glossyRaw[index * 2u];
            float rawDist  = glossyRaw[index * 2u + 1u].x;
            float distance = mirror ? rawDist : unpackHalf2x16(floatBitsToUint(rawDist)).x;
            vec3  view            = DenoiseView(guide.position);
            bool  parallax        = !GlossyViewDirectionsUnchanged();
            vec3  virtualPosition = guide.position - view * distance;
            vec4  slow = vec4(0), fast = vec4(0), moments = vec4(0);
            float weight       = 0.0;
            uint  historyState = glossy.extent.z & 3u;
            bool  historyValid = (!GlossyDeterministicMirror(guide, aniso) || (distance > 0.0 && hybrid.resolution.w != 0u))
                              && historyState != 0u && (!roughSample || historyState == 1u)
                              && glossy.control.x != 0.0 && hybrid.reflection.y != 0u;
            if (historyValid && hybrid.resolution.w != 0u)
            {
                GlossyHistory  old       = glossyPrevious[index];
                GIDenoiseGuide oldGuide  = GlossyHistoryGuide(old, roughSample);
                float          oldAniso  = GlossyHistoryAnisotropy(old);
                bool           oldMirror = oldAniso <= 0.0 && oldGuide.roughness < glossy.control.w;
                if (old.moments.z > 0.0 && mirror == oldMirror && (aniso > 0.0) == (oldAniso > 0.0)
                    && abs(aniso - oldAniso) <= 0.15 && DenoiseHistoryRejection(guide, oldGuide, true) == 0.0)
                {
                    slow    = old.slow;
                    fast    = old.fast;
                    moments = old.moments;
                    weight  = 1.0;
                }
            }
            else if (historyValid)
            {
                float effRough   = GlossyEffectiveRoughness(guide.roughness, aniso);
                bool  tryVirtual = mirror && parallax && distance > 0.0;
                if (tryVirtual)
                {
                    vec4 virtualClip = hybrid.previousProjectionView * vec4(virtualPosition, 1);
                    GlossySampleReprojection(virtualClip, guide, aniso, mirror, true, virtualPosition, distance, slow, fast,
                                             moments, weight);
                }
                float reflectedMotion = 0.0;
                if (!mirror && parallax)
                {
                    float          axisDistance = unpackHalf2x16(floatBitsToUint(rawDist)).y;
                    GIDenoiseGuide previous     = guide;
                    if (axisDistance >= 0.0 && GlossyReflectionCorrespondence(p, previous, view, axisDistance, reflectedMotion))
                    {
                        vec4 clip = hybrid.previousProjectionView * vec4(previous.position, 1);
                        GlossySampleReprojection(clip, previous, aniso, false, false, virtualPosition, distance, slow, fast,
                                                 moments, weight);
                    }
                }
                if (weight < .01 && !tryVirtual)
                {
                    vec4 surfaceClip = hybrid.previousProjectionView * vec4(guide.position, 1);
                    GlossySampleReprojection(surfaceClip, guide, aniso, mirror, false, virtualPosition, distance, slow, fast,
                                             moments, weight);
                    if (weight >= .01 && !mirror && parallax)
                    {
                        vec3 oldView =
                            normalize(hybrid.previousViewPosition.w < .5 ? hybrid.previousViewDirection.xyz
                                                                         : hybrid.previousViewPosition.xyz - guide.position);
                        vec3 curLobe = reflect(-view, guide.normal);
                        vec3 oldLobe = reflect(-oldView, guide.normal);
                        // A receiver-locked history is only valid while the reflected direction
                        // remains inside the GGX lobe. Limit its age in units of frames of angular motion.
                        float motion    = acos(clamp(dot(curLobe, oldLobe), -1.0, 1.0));
                        float lobeWidth = 2.0 * atan(effRough * effRough);
                        float support   = pow(lobeWidth / max(motion, 1e-5), 2.0 / 3.0);
                        // Without a corresponding reflected sample, receiver-locked observations
                        // lose their pixel footprint as the reflected image moves across the surface.
                        support   = min(support, 1.0 / max(reflectedMotion, 1e-5));
                        moments.z = min(moments.z, weight * support);
                    }
                }
            }
            slow /= max(weight, 1e-20);
            fast /= max(weight, 1e-20);
            // A partially rejected footprint carries fewer observations. Renormalize the
            // signal, but keep the surviving sample count for the next update.
            float survivingAge = moments.z;
            if (weight >= .01 && !mirror)
            {
                // Interpolating an accepted mean preserves its observations. Retain partial
                // support across a curved surface while still reducing one-sided history.
                survivingAge /= sqrt(clamp(weight, .01, 1.0));
            }
            moments                             /= max(weight, 1e-20);
            const float kGlossyStationaryFrames  = 64.0;
            // A perspective camera rotating about its eye keeps the outgoing direction at each
            // reprojected surface point. Its accepted history has the same angular support.
            bool        stationary               = historyState == 1u && !parallax;
            float       ageLimit                 = stationary ? kGlossyStationaryFrames : kGlossyHistoryFrames;
            bool        stale                    = historyState == 2u && mirror && survivingAge > kGlossyHistoryFrames;
            float       age                      = weight >= .01 && !stale ? min(survivingAge + 1.0, ageLimit) : 1.0;
            vec4        filteredCurrent          = current;
            vec4        nextFast                 = mix(fast, filteredCurrent, 1.0 / min(age, 4.0));
            result.slow   = mix(slow, filteredCurrent, 1.0 / age);
            result.fast   = nextFast;
            float filteredLuminance = GlossyLuma(filteredCurrent.rgb);
            float momentWindow      = min(age, stationary ? 32.0 : 8.0);
            float trackedDistance   = distance;
            if (!mirror)
            {
                if (distance > 0.0)
                {
                    trackedDistance =
                        (weight >= .01 && moments.y > 0.0) ? mix(moments.y, distance, 1.0 / momentWindow) : distance;
                }
                else
                {
                    trackedDistance = (weight >= .01 && moments.y > 0.0 && result.slow.a < 0.95) ? moments.y : 0.0;
                }
            }
            result.moments = vec4(mix(moments.x, filteredLuminance * filteredLuminance, 1.0 / momentWindow), trackedDistance,
                                  age, mix(moments.w, filteredLuminance, 1.0 / momentWindow));
        }
        // A sparse ray has no radiance between lattice samples. The surface guide still
        // belongs to this texel, so a separable filter can carry neighboring observations across it.
        if (result.moments.z > 0.0 || ((glossy.extent.z & 8u) != 0u && guide.roughness >= glossy.control.z))
        {
            result.position = uvec4(floatBitsToUint(guide.position), guide.identity);
            result.normal =
                uvec4(floatBitsToUint(EncodeGBufferNormal(guide.normal)), packUnorm2x16(vec2(guide.roughness, aniso)),
                      packUnorm2x16(EncodeGBufferNormal(guide.geometric)));
        }
        glossyCurrent[index] = result;
    }
    if (subgroupBallot(cellHasGlossy) != uvec4(0u) && subgroupElect())
    {
        atomicOr(sTileGlossy, 1u);
    }
    barrier();
    if (gl_LocalInvocationIndex == 0u)
    {
        uvec2 tileGrid = (glossy.extent.xy + 7u) >> 3u;
        glossyTileMask[gl_WorkGroupID.y * tileGrid.x + gl_WorkGroupID.x] = sTileGlossy;
    }
}
