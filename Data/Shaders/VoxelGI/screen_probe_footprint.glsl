// A reprojected anchor can reach the two-spacing cubic kernel from the third ring of owner tiles.
const uint kProbeOwnerWidth = 7u;
const uint kProbeFootprints = 2u * kProbeOwnerWidth * kProbeOwnerWidth;
const uint kProbeMaskWords  = (kProbeFootprints + 31u) / 32u;

uint ProbeFootprintIndex(uint tap)
{
    ivec2 owner      = ivec2(gl_WorkGroupID.xy);
    uint  cell       = tap >> 1u;
    ivec2 coordinate = owner + ivec2(int(cell % kProbeOwnerWidth), int(cell / kProbeOwnerWidth)) - int(kProbeOwnerWidth / 2u);
    uint  base       = uint(coordinate.x) + uint(coordinate.y) * screenProbe.grid.x;
    return (tap & 1u) != 0u ? screenProbe.grid.z + base / screenProbe.adaptiveTiles : base;
}

bool ProbeTileFootprint(uint tap, out uint index, out ScreenProbe probe, out vec2 pixel)
{
    ivec2 owner      = ivec2(gl_WorkGroupID.xy);
    uint  cell       = tap / 2u;
    ivec2 coordinate = owner + ivec2(cell % kProbeOwnerWidth, cell / kProbeOwnerWidth) - int(kProbeOwnerWidth / 2u);
    bool  valid      = all(greaterThanEqual(coordinate, ivec2(0))) && all(lessThan(coordinate, ivec2(screenProbe.grid.xy)));
    if (valid)
    {
        uint base     = uint(coordinate.x) + uint(coordinate.y) * screenProbe.grid.x;
        bool adaptive = (tap & 1u) != 0u;
        index         = adaptive ? screenProbe.grid.z + base / screenProbe.adaptiveTiles : base;
        probe         = probes[index];
        valid = probe.position.w != 0.0 && (!adaptive || all(equal(ivec2(probe.source.yz / screenProbe.spacing), coordinate)));
        if (valid)
        {
            pixel           = ProbeProject(probe.position.xyz, screenProbe.projectionView);
            vec2 tileCenter = (vec2(owner) + .5) * float(screenProbe.spacing);
            valid           = all(lessThan(abs(pixel - tileCenter), vec2(2.5 * float(screenProbe.spacing))));
        }
    }
    return valid;
}
