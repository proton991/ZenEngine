#ifndef ZEN_WORLD_CACHE_LIGHTING
#define ZEN_WORLD_CACHE_LIGHTING
#include "../Common/light_parameters.glsl"
const uint kWorldEditCapacity = 32u;
struct WorldLightEdit
{
    SceneLight before;
    SceneLight after;
    uvec4      stamp;
};
// Whether an edit added light anywhere: an added, enabled, brightened, recoloured, moved or re-aimed source.
bool WorldEditAddsLight(SceneLight before, SceneLight after)
{
    bool sameSource = after.positionRange == before.positionRange && after.directionType == before.directionType
                   && after.coneShadow == before.coneShadow;
    return after.colorIntensity.w > 0.0
        && (!sameSource
            || any(greaterThan(after.colorIntensity.rgb * after.colorIntensity.w,
                               before.colorIntensity.rgb * before.colorIntensity.w)));
}
// Whether an edit took light away anywhere: a removed, disabled, dimmed, recoloured, moved or re-aimed source,
// or one that changed estimator class.
bool WorldEditTakesLight(SceneLight before, SceneLight after)
{
    bool sameSource = after.positionRange == before.positionRange && after.directionType == before.directionType
                   && after.coneShadow == before.coneShadow;
    return before.colorIntensity.w > 0.0
        && (!sameSource
            || any(lessThan(after.colorIntensity.rgb * after.colorIntensity.w,
                            before.colorIntensity.rgb * before.colorIntensity.w)));
}
#ifdef WRC_LIGHTING_WRITE
layout(std430, set = 1, binding = 78) buffer WorldCacheLighting
#else
layout(std430, set = 1, binding = 78) readonly buffer WorldCacheLighting
#endif
{
    uvec4          cacheStats;   // exact probe hits, other probe hits, resident cells, inserts rejected
    uvec4          lookupCounts; // parent usable, absent, unresolved, last global lighting edit frame
    uvec4          sourceSignature;
    uvec4          lightChange;
    uvec4          editSources;
    vec4           changedMinimum;
    vec4           changedMaximum;
    vec4           previousLights[33];
    uvec4          lightFootprint[9];
    uvec4          nextLightFootprint[9];
    uvec4          editLog; // Next write index, valid entries, last overwritten frame, local response enabled.
    uvec4          lastLightIds[16];
    SceneLight     lastLights[33];
    WorldLightEdit lightEdits[kWorldEditCapacity];
    vec4           lastEnvironment, lastOrientation;
    // Each entry retains the state immediately before an edit. Sparse cells walk back to lastSample.
    vec4  envBefore[8], orientationBefore[8];
    uvec4 envFrames[2];
    uvec4 envLog;
    uvec4 responseLog; // last settled edit, current frame, direct/feedback warmup confidence
    // Movable lights and the light ball keep their own pose log. A light that moves every frame
    // cannot evict a settled edit that sparse cells still need to reconstruct.
    uvec4          movingLog; // next write index, valid entries, last overwritten frame, last moving edit frame
    WorldLightEdit movingEdits[kWorldEditCapacity];
    // Frames of the last settled edit that took light away (x) and that added light (y), and of the addition that
    // started the current run (z): additions less than kWorldAddedFloorFrames apart share one window schedule.
    uvec4 editKindLog;
    // Last, for the CPU seed-count readback.
    uvec4 seedCounts; // age-zero probes, exact warm hits, warm parent hits
};
#include "history_response.glsl"
// After a settled light edit, the light it added or took away fills or drains through feedback over about
// window / (1 - loop gain) cache resolves. For a while, cache cells and probes it may have changed keep a short
// window of fixed length. Restarting them on the edit's evidence left each cell with a few one-light samples, and
// readers that dropped their own history showed that noise as flicker; a long history lagged the change by
// hundreds of frames. Light taken away can leave a value many times its new level, which takes about ln(old / new)
// time constants to drain, so a removal holds the window for kWorldEditHold frames. Added light fills in about
// three; holding it longer only kept the short window's noise. Only where added light may make up a value is the
// window also a floor: a light switched on restarted the records it reached. Light taken away keeps its evidence,
// with which the cache and probes track a slider drag closely; a floor made them trail it by a window.
const uint kWorldEditHold       = 256u;
const uint kWorldAddedLightHold = 64u;
const uint kWorldEditWindow     = 4u;
// Frames after an edit added light during which a cache record's window is also a floor. The restarts it prevents
// happen on the edit's first frames; held for the whole added-light hold, the floor left the multi-bounce fill a
// slow tail once it ended (LocalNativeProbesRecoverLighting read the relit cache 5% low 64 frames after an edit).
const uint kWorldAddedFloorFrames = 16u;
// Added light enters cache records through a window, which is also a floor (kWorldAddedFloorFrames). It starts at
// kWorldAddedStartWindow observations and shortens by one per frame to kWorldAddedWindow. On the first frames after
// a light switches on, little of its light has arrived, so a short window put the most noise on screen relative to
// the image; once the window is short, the light it averages is established. The cache and the probes each average
// added light, so their two windows together set how fast it fills in.
const uint kWorldAddedStartWindow = 12u;
const uint kWorldAddedWindow      = 4u;
uint       WorldAddedWindow(uint age)
{
    return max(kWorldAddedWindow, kWorldAddedStartWindow - min(age, kWorldAddedStartWindow));
}
// Frames since the current run of additions started (editKindLog.z); the window schedule counts from there, so an
// edit that only takes light away, or a later step of the same slider drag, does not restart it.
uint WorldAddedRunAge()
{
    return responseLog.y - editKindLog.z;
}
// The share of an edit's added light that a record observed every frame since the edit has taken in through
// WorldAddedWindow, `age` frames after the edit, which came `offset` frames into its run of additions.
float WorldAddedLightShare(uint age, uint offset)
{
    uint  ramp = kWorldAddedStartWindow > kWorldAddedWindow ? kWorldAddedStartWindow - kWorldAddedWindow : 0u;
    uint  last = offset + age;
    float kept = 1.0;
    for (uint frame = offset; frame <= last && frame < ramp; ++frame)
    {
        kept *= 1.0 - 1.0 / float(WorldAddedWindow(frame));
    }
    uint first  = max(offset, ramp);
    kept       *= pow(1.0 - 1.0 / float(kWorldAddedWindow), float(last >= first ? last + 1u - first : 0u));
    return 1.0 - kept;
}
// Unshadowed irradiance/pi, on a surface facing each source, that settled edits in the last `elapsed` frames and still
// on hold took away here (x) and added here (y), and the light they took away net of the light they added back (z).
// Neither occluders nor the surface's orientation limit the light a source can bounce into a record, so this bounds
// how much of a record the edits could have changed, directly or through other records. A moved, re-aimed or
// reshaped source counts with both its states. With `split`, moving lights belong to their own estimator.
vec3 WorldChangedIrradiance(vec3 position, bool split, uint elapsed)
{
    vec3 changed = vec3(0);
    uint window  = min(elapsed, kWorldEditHold);
    if (responseLog.x != 0u && responseLog.y - responseLog.x < window)
    {
        for (uint i = 0u; i < editLog.y; ++i)
        {
            WorldLightEdit edit = lightEdits[(editLog.x + kWorldEditCapacity - 1u - i) % kWorldEditCapacity];
            uint           age  = responseLog.y - edit.stamp.x;
            if (age >= window)
            {
                break;
            }
            // A class change moves the light between the settled and moving estimators.
            if (split && edit.before.coneShadow.w != 0.0)
            {
                edit.before.colorIntensity.w = 0.0;
            }
            if (split && edit.after.coneShadow.w != 0.0)
            {
                edit.after.colorIntensity.w = 0.0;
            }
            bool  sameSource = edit.after.positionRange == edit.before.positionRange
                            && edit.after.directionType == edit.before.directionType
                            && edit.after.coneShadow.xyz == edit.before.coneShadow.xyz;
            vec3  direction;
            float distance;
            vec3  before  = EvaluateLight(edit.before, position, direction, distance);
            vec3  after   = EvaluateLight(edit.after, position, direction, distance);
            vec3  taken   = sameSource ? max(before - after, vec3(0)) : before;
            vec3  added   = sameSource ? max(after - before, vec3(0)) : after;
            changed.x    += dot(taken, vec3(.2126, .7152, .0722)) / 3.14159265;
            changed.y    += age < kWorldAddedLightHold ? dot(added, vec3(.2126, .7152, .0722)) / 3.14159265 : 0.0;
            changed.z    += dot(before - after, vec3(.2126, .7152, .0722)) / 3.14159265;
        }
    }
    changed.z = max(changed.z, 0.0);
    return changed;
}
// Whether edits still on hold may have changed all of a value of this luminance (x), and whether light they added
// may make up all of it (y). Every such edit counts: during a slider drag, the latest step alone changes almost
// nothing.
bvec2 WorldHoldsEditedLight(vec3 position, float luminance, bool split)
{
    vec3  changed = WorldChangedIrradiance(position, split, kWorldEditHold);
    float total   = changed.x + changed.y;
    return bvec2(total > 0.0 && total >= luminance, changed.y > 0.0 && changed.y >= luminance);
}
// Only probes that observed an edit wait for the secondary cache to refill. Its
// feedback confidence accounts for the successive direct and indirect solves.
float ProbeObservationConfidence(vec2 prior)
{
    float startup = uintBitsToFloat(responseLog.w);
    float settled = uintBitsToFloat(sourceSignature.w);
    return max(.001, min(startup, mix(1.0, settled, smoothstep(.005, .1, prior.x))) * prior.y);
}
bool WorldMovingHistoryComplete(uint elapsed)
{
    return movingLog.z == 0u || responseLog.y - movingLog.z >= elapsed;
}
bool WorldFollowsLocalEdit(uint signature)
{
    return lightChange.z != 0u && signature != 0u && any(equal(editSources, uvec4(signature)));
}
float WorldDistantFromEdit(vec3 position)
{
    vec3  delta = max(max(changedMinimum.xyz - position, position - changedMaximum.xyz), vec3(0));
    float size  = max(length(changedMaximum.xyz - changedMinimum.xyz), 1e-6);
    return lightChange.z != 0u ? smoothstep(2.0 * size, 6.0 * size, length(delta)) : 0.0;
}
#endif
