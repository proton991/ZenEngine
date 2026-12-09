#ifndef ZEN_RAY_OPTICAL_INTERFACE
#define ZEN_RAY_OPTICAL_INTERFACE
// A plane-parallel transmission can translate a ray without changing its direction.
bool RayDirectionPreserved(vec3 initial, vec3 outgoing)
{
    vec3 delta = outgoing - initial;
    return dot(delta, delta) < 1e-10;
}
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
// A perturbed shading normal can send an outgoing branch through the wrong
// triangle hemisphere. Resolve that crossing on the geometric interface.
float RayInterfaceDirections(vec3 incoming, vec3 normal, vec3 geometric, float eta, out vec3 mirrored, out vec3 transmitted)
{
    transmitted = refract(incoming, normal, eta);
    mirrored    = reflect(incoming, normal);
    bool tir    = dot(transmitted, transmitted) == 0.0;
    if (tir ? dot(mirrored, geometric) <= 0.0 : dot(transmitted, geometric) >= 0.0)
    {
        normal      = geometric;
        transmitted = refract(incoming, normal, eta);
        mirrored    = reflect(incoming, normal);
    }
    else if (dot(mirrored, geometric) <= 0.0)
    {
        mirrored = reflect(incoming, geometric);
    }
    return clamp(-dot(incoming, normal), 0.0, 1.0);
}
bool AdvanceRayInterface(uint                 crossing,
                         uint                 material,
                         vec3                 normal,
                         vec3                 geometric,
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
        vec3  mirrored;
        vec3  transmitted;
        RayInterfaceDirections(direction, normal, geometric, incidentIOR / outgoingIOR, mirrored, transmitted);
        reflected = dot(transmitted, transmitted) == 0.0;
        direction = normalize(reflected ? mirrored : transmitted);
        if (!reflected && (entering || leaving != 0u))
        {
            if (entering)
            {
                if (media.depth < kRayContinuationLimit)
                {
                    media.materials[++media.depth] = destination;
                }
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
