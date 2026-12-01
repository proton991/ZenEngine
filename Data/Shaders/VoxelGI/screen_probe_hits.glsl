uint ProbeRecordSlot(uint index, uint ray, uint batch)
{
    return (batch * screenProbe.grid.w + index) * uint(ZEN_SCREEN_PROBE_RAYS) + ray;
}
#include "probe_hit_records.glsl"
