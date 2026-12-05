#ifndef ZEN_RAY_OPTICAL_INTERFACE
#define ZEN_RAY_OPTICAL_INTERFACE
const uint kAir = 0xffffffffu;
float      RayMediumIOR(uint medium, int channel, inout bool dispersive)
{
    float ior = 1.0;
    if (kTraceSolidMedia && medium != kAir)
    {
        Material material = LoadRayHitMaterial(medium);
        ior               = max(material.specularColorIor.w, 1.0);
        float spread      = (ior - 1.0) * .025 * material.attenuationColorDispersion.w;
        dispersive        = dispersive || spread > 0.0;
        ior               = max(1.0, ior + float(channel - 1) * spread);
    }
    return ior;
}
vec3 RayMediumAttenuation(uint medium, float distance)
{
    vec3 attenuation = vec3(1);
    if (kTraceSolidMedia && medium != kAir)
    {
        Material material = LoadRayHitMaterial(medium);
        if (material.volumeIridescence.y > 0.0)
        {
            attenuation = pow(clamp(material.attenuationColorDispersion.rgb, vec3(1e-6), vec3(1)),
                              vec3(distance / material.volumeIridescence.y));
        }
    }
    return attenuation;
}

// Four traced continuations can enter at most four nested media.
const uint kRayContinuationLimit = 4u;
struct RayMediumState
{
    uint materials[5];
    uint depth;
};
void BeginRayMedia(out RayMediumState media)
{
    media.depth        = 0u;
    media.materials[0] = kAir;
}
bool AdvanceRayInterface(uint                 crossing,
                         uint                 material,
                         vec3                 normal,
                         vec3                 transmission,
                         float                firstDistance,
                         int                  channel,
                         inout RayMediumState media,
                         inout vec3           direction,
                         inout vec3           weight,
                         inout bool           dispersive)
{
    bool reflected = false;
    if (kTraceSolidMedia && (crossing == kRadianceEnter || crossing == kRadianceExit))
    {
        bool entering = crossing == kRadianceEnter;
        if (!entering && media.depth == 0u)
        {
            media.materials[++media.depth]  = material;
            weight                         *= RayMediumAttenuation(material, firstDistance);
        }
        uint incident = media.materials[media.depth];
        uint leaving  = media.depth;
        if (!entering)
        {
            while (leaving > 0u && media.materials[leaving] != material)
            {
                --leaving;
            }
        }
        uint  destination = entering ? material : (leaving == media.depth ? media.materials[leaving - 1u] : incident);
        float incidentIOR = RayMediumIOR(incident, channel, dispersive);
        float outgoingIOR = RayMediumIOR(destination, channel, dispersive);
        vec3  transmitted = refract(direction, normal, incidentIOR / outgoingIOR);
        reflected         = dot(transmitted, transmitted) == 0.0;
        direction         = reflected ? reflect(direction, normal) : normalize(transmitted);
        if (!reflected && (entering || leaving != 0u))
        {
            if (entering)
            {
                media.materials[++media.depth] = destination;
            }
            else
            {
                for (uint j = leaving; j < media.depth; ++j)
                {
                    media.materials[j] = media.materials[j + 1u];
                }
                --media.depth;
            }
        }
    }
    if (!reflected)
    {
        weight *= transmission;
    }
    return reflected;
}
#endif
