#define GLOSSY_HISTORY_WRITE
#define GLOSSY_RAW_READ
#include "glossy_reflection.glsl"
#ifdef GLOSSY_UNCOVERED_INDIRECT_INIT
layout(std430, set = 1, binding = 143) writeonly buffer GlossyUncoveredIndirect
{
    uvec4 glossyUncoveredIndirect;
};
#endif
layout(local_size_x = 8, local_size_y = 8) in;
void main()
{
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
#ifdef GLOSSY_UNCOVERED_INDIRECT_INIT
    if (p == ivec2(0))
    {
        glossyUncoveredIndirect = uvec4(0u, 1u, 1u, 0u);
    }
#endif
    if (GlossyInView(p))
    {
        uint           index  = GlossyIndex(p);
        GIDenoiseGuide guide  = DenoiseGuide(GlossyPixel(p));
        GlossyHistory  result = GlossyEmpty();
        if (GlossyReceiver(guide))
        {
            vec4  current         = glossyRaw[index * 2u];
            float distance        = glossyRaw[index * 2u + 1u].x;
            vec3  view            = DenoiseView(guide.position);
            bool  parallax        = hybrid.previousViewPosition != sceneUbo.viewPosition
                                 || (sceneUbo.viewPosition.w < .5 && hybrid.previousViewDirection.xyz != sceneUbo.lightInfo.yzw);
            vec3  virtualPosition = guide.position - view * distance;
            vec4  clip = hybrid.previousProjectionView * vec4(parallax && distance > 0.0 ? virtualPosition : guide.position, 1);
            vec2  oldPixel = GlossyCoordinate((clip.xy / max(clip.w, 1e-20) * .5 + .5) * vec2(hybrid.resolution.xy) - .5);
            ivec2 base     = ivec2(floor(oldPixel));
            vec2  fraction = fract(oldPixel);
            vec4  slow = vec4(0), fast = vec4(0), moments = vec4(0);
            float weight       = 0.0;
            uint  historyState = glossy.extent.z & 3u;
            bool  historyValid =
                !GlossyDeterministicMirror(guide) && historyState != 0u && glossy.control.x != 0.0 && hybrid.reflection.y != 0u;
            if (historyValid && hybrid.resolution.w != 0u)
            {
                GlossyHistory  old      = glossyPrevious[index];
                GIDenoiseGuide oldGuide = GlossyHistoryGuide(old);
                if (old.moments.z > 0.0 && (guide.roughness < glossy.control.w) == (oldGuide.roughness < glossy.control.w)
                    && DenoiseHistoryRejection(guide, oldGuide, true) == 0.0)
                {
                    slow    = old.slow;
                    fast    = old.fast;
                    moments = old.moments;
                    weight  = 1.0;
                }
            }
            else if (historyValid && clip.w > 0.0)
            {
                vec4  wx = CatmullRomWeights(fraction.x), wy = CatmullRomWeights(fraction.y);
                vec3  cubicSlow = vec3(0), cubicFast = vec3(0);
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
                        ivec2 q = base + ivec2(x, y);
                        if (GlossyInView(q))
                        {
                            GlossyHistory  old      = glossyPrevious[GlossyIndex(q)];
                            GIDenoiseGuide oldGuide = GlossyHistoryGuide(old);
                            bool valid              = old.moments.z > 0.0
                                                   && (guide.roughness < glossy.control.w) == (oldGuide.roughness < glossy.control.w)
                                                   && DenoiseHistoryRejection(guide, oldGuide, true) == 0.0;
                            if (parallax && distance > 0.0)
                            {
                                vec3 oldView = normalize(hybrid.previousViewPosition.w < .5
                                                             ? hybrid.previousViewDirection.xyz
                                                             : hybrid.previousViewPosition.xyz - oldGuide.position);
                                valid        = valid && old.moments.y > 0.0
                                            && length(oldGuide.position - oldView * old.moments.y - virtualPosition)
                                                   <= max(.005, .1 * distance);
                            }
                            if (x >= 0 && x <= 1 && y >= 0 && y <= 1)
                            {
                                vec2  w             = mix(vec2(1) - fraction, fraction, vec2(x, y));
                                float contribution  = valid ? w.x * w.y : 0.0;
                                slow               += old.slow * contribution;
                                fast               += old.fast * contribution;
                                moments            += old.moments * contribution;
                                weight             += contribution;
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
                    // Preserve moments, age and visibility's positive bilinear footprint.
                    // Repeated bilinear color reprojection otherwise diffuses reflected edges.
                    slow.rgb = max(cubicSlow / cubicWeight, vec3(0)) * weight;
                    fast.rgb = max(cubicFast / cubicWeight, vec3(0)) * weight;
                }
                // Repeated subpixel reprojection spreads reflected edges. Keep long histories
                // on exact texel hits and replace interpolated history more quickly.
                vec2 interpolation  = fraction * (1.0 - fraction);
                moments.z          *= 1.0 - .25 * max(interpolation.x, interpolation.y);
            }
            slow /= max(weight, 1e-20);
            fast /= max(weight, 1e-20);
            // A partially rejected footprint carries fewer observations. Renormalize the
            // signal, but keep the surviving sample count for the next update.
            float survivingAge = moments.z;
            if (weight >= .01 && guide.roughness >= glossy.control.w)
            {
                // Interpolating an accepted mean preserves its observations. Retain partial
                // support across a curved surface while still reducing one-sided history.
                survivingAge /= sqrt(clamp(weight, .01, 1.0));
            }
            moments                             /= max(weight, 1e-20);
            const float kGlossyStationaryFrames  = 64.0;
            bool        stationary               = historyState == 1u && hybrid.resolution.w != 0u;
            float       ageLimit                 = stationary ? kGlossyStationaryFrames : kGlossyHistoryFrames;
            bool        stale = historyState == 2u && guide.roughness < glossy.control.w && survivingAge > kGlossyHistoryFrames;
            float       age   = weight >= .01 && !stale ? min(survivingAge + 1.0, ageLimit) : 1.0;
            float       luminance       = GlossyLuma(current.rgb);
            vec4        filteredCurrent = current;
            if (stationary && guide.roughness >= glossy.control.w && survivingAge >= 8.0)
            {
                float historySigma = sqrt(max(0.0, moments.x - moments.w * moments.w));
                float slowLevel    = max(GlossyLuma(slow.rgb), max(slow.r, max(slow.g, slow.b)) * .25);
                float currentLevel = max(luminance, max(current.r, max(current.g, current.b)) * .25);
                float maxLevel     = max(slowLevel * 4.0 + 3.0 * historySigma + .1, .2);
                if (currentLevel > maxLevel)
                {
                    filteredCurrent.rgb *= maxLevel / currentLevel;
                }
            }
            vec4 nextFast   = mix(fast, filteredCurrent, 1.0 / min(age, 4.0));
            result.position = uvec4(floatBitsToUint(guide.position), guide.identity);
            result.normal = uvec4(floatBitsToUint(EncodeGBufferNormal(guide.normal)), packUnorm2x16(vec2(guide.roughness, 0.0)),
                                  packUnorm2x16(EncodeGBufferNormal(guide.geometric)));
            result.slow   = mix(slow, filteredCurrent, 1.0 / age);
            result.fast   = nextFast;
            float filteredLuminance = GlossyLuma(filteredCurrent.rgb);
            float momentWindow      = min(age, stationary ? 32.0 : 8.0);
            result.moments = vec4(mix(moments.x, filteredLuminance * filteredLuminance, 1.0 / momentWindow), distance, age,
                                  mix(moments.w, filteredLuminance, 1.0 / momentWindow));
        }
        glossyCurrent[index] = result;
    }
}
