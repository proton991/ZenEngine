#define SCREEN_PROBE_WRITE
#define SCREEN_LIGHT_WRITE
#define SCREEN_PROBE_CLEAR
#define SCREEN_CDF_WRITE
#define SCREEN_PROBE_COMPUTE
#include "screen_probe.glsl"
layout(local_size_x = 64) in;
void main()
{
    uint index = ProbeGroupIndex();
    uint lane  = gl_LocalInvocationID.x;
    if (index < screenProbe.grid.w)
    {
        if (lane == 0u)
        {
            ScreenProbe empty               = ScreenProbe(vec4(0), vec4(0), uvec4(0xffffffffu, 0, 0, 0));
            probes[index]                   = empty;
            previousProbes[0].values[index] = empty;
#if ZEN_SCREEN_PROBE_HISTORY_FRAMES > 2
            previousProbes[1].values[index] = empty;
#endif
#if ZEN_SCREEN_PROBE_HISTORY_FRAMES > 3
            previousProbes[2].values[index] = empty;
#endif
        }
        for (uint item = lane; item < screenProbe.layoutInfo.z; item += gl_WorkGroupSize.x)
        {
            uint address                        = index * screenProbe.layoutInfo.z + item;
            uint word                           = item < 32u ? packUnorm2x16((vec2(1.0, 2.0) + float(2u * item)) / 64.0) : 0u;
            probeCDF[address]                   = word;
            previousProbeCDF[0].values[address] = word;
#if ZEN_SCREEN_PROBE_HISTORY_FRAMES > 2
            previousProbeCDF[1].values[address] = word;
#endif
#if ZEN_SCREEN_PROBE_HISTORY_FRAMES > 3
            previousProbeCDF[2].values[address] = word;
#endif
        }
        for (uint item = lane; item < screenProbe.layoutInfo.x; item += gl_WorkGroupSize.x)
        {
            probeLighting[ProbeLightingAddress(index, item)]                   = vec4(0);
            previousProbeLighting[0].values[ProbeLightingAddress(index, item)] = vec4(0);
#if ZEN_SCREEN_PROBE_HISTORY_FRAMES > 2
            previousProbeLighting[1].values[ProbeLightingAddress(index, item)] = vec4(0);
#endif
#if ZEN_SCREEN_PROBE_HISTORY_FRAMES > 3
            previousProbeLighting[2].values[ProbeLightingAddress(index, item)] = vec4(0);
#endif
        }
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
        for (uint item = lane; item < ZEN_SCREEN_PROBE_ATLAS_CELLS; item += gl_WorkGroupSize.x)
        {
            probeSpecularData[index * ZEN_SCREEN_PROBE_ATLAS_CELLS + item]                   = uvec2(0);
            previousProbeSpecularData[0].values[index * ZEN_SCREEN_PROBE_ATLAS_CELLS + item] = uvec2(0);
#    if ZEN_SCREEN_PROBE_HISTORY_FRAMES > 2
            previousProbeSpecularData[1].values[index * ZEN_SCREEN_PROBE_ATLAS_CELLS + item] = uvec2(0);
#    endif
#    if ZEN_SCREEN_PROBE_HISTORY_FRAMES > 3
            previousProbeSpecularData[2].values[index * ZEN_SCREEN_PROBE_ATLAS_CELLS + item] = uvec2(0);
#    endif
        }
#endif
    }
}
