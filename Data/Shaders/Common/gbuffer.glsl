#ifndef ZEN_GBUFFER_GLSL
#define ZEN_GBUFFER_GLSL

vec2 GBufferSignNotZero(vec2 value)
{
    // sign(0) would collapse the negative-Z pole and octahedron seams.
    return mix(vec2(-1.0), vec2(1.0), greaterThanEqual(value, vec2(0.0)));
}

vec2 EncodeGBufferNormal(vec3 normal)
{
    normal       /= abs(normal.x) + abs(normal.y) + abs(normal.z);
    vec2 encoded  = normal.xy;
    if (normal.z < 0.0)
    {
        encoded = (1.0 - abs(encoded.yx)) * GBufferSignNotZero(encoded);
    }
    return encoded * 0.5 + 0.5;
}

vec3 DecodeGBufferNormal(vec2 encoded)
{
    vec2 folded  = encoded * 2.0 - 1.0;
    vec3 normal  = vec3(folded, 1.0 - abs(folded.x) - abs(folded.y));
    normal.xy   -= GBufferSignNotZero(normal.xy) * clamp(-normal.z, 0.0, 1.0);
    return normalize(normal);
}

vec3 ReconstructGBufferPosition(vec2 pixelCenter, ivec2 extent, float depth, mat4 inverseViewProjection)
{
    // The camera projection already flips Y. Vulkan device Z is in [0,1].
    vec2 ndc      = pixelCenter / vec2(extent) * 2.0 - 1.0;
    vec4 position = inverseViewProjection * vec4(ndc, depth, 1.0);
    return position.xyz / position.w;
}

const float kGBufferPi = 3.141592653589793;

mat3 GBufferCanonicalBasis(vec3 normal)
{
    vec3 axis = abs(normal.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
    vec3 t    = normalize(cross(axis, normal));
    return mat3(t, cross(normal, t), normal);
}

// Pack KHR_materials_anisotropy into offscreen_roughness.ba without disturbing bit 7 of .b (unlit > 0.5).
// GGX anisotropy is 180-degree symmetric (T == -T), so azimuth wraps cleanly into [0, pi).
vec2 EncodeGBufferAnisotropy(vec3 normal, vec3 tangent, float anisotropy)
{
    mat3  basis = GBufferCanonicalBasis(normal);
    float angle = atan(dot(tangent, basis[1]), dot(tangent, basis[0]));
    if (angle < 0.0)
    {
        angle += kGBufferPi;
    }
    return vec2(clamp(anisotropy, 0.0, 1.0) * (127.0 / 255.0), fract(angle / kGBufferPi));
}

// Lit isotropic coatings use codes 128..254 for the octahedral X coordinate.
// The alpha channel supplies Y, leaving the base normal and roughness intact.
vec2 EncodeGBufferCoat(vec3 normal)
{
    vec2 oct = EncodeGBufferNormal(normal);
    return vec2((128.0 + round(oct.x * 126.0)) / 255.0, oct.y);
}
// Existing G-buffer consumers treat albedo alpha below 0.1 as an empty pixel.
vec2 GBufferCoatRoughnessEncoding()
{
    return vec2(26.0, 229.0) / 255.0;
}
float EncodeGBufferCoatRoughness(float roughness)
{
    vec2 encoding = GBufferCoatRoughnessEncoding();
    return encoding.x + encoding.y * roughness;
}
float DecodeGBufferCoatRoughness(float encoded)
{
    vec2 encoding = GBufferCoatRoughnessEncoding();
    return clamp((encoded - encoding.x) / encoding.y, 0.0, 1.0);
}
bool GBufferHasCoat(vec4 mr)
{
    return mr.b > 0.5 && mr.b < (254.5 / 255.0);
}
vec3 DecodeGBufferCoat(vec4 mr)
{
    return DecodeGBufferNormal(vec2((mr.b * 255.0 - 128.0) / 126.0, mr.a));
}
float DecodeGBufferAnisotropyStrength(vec4 mr)
{
    return (mr.b < 0.5 && mr.b > (0.5 / 255.0)) ? clamp(mr.b * (255.0 / 127.0), 0.0, 1.0) : 0.0;
}

float DecodeGBufferAnisotropy(vec4 mr, vec3 normal, out vec3 tangent, out vec3 bitangent)
{
    mat3  basis      = GBufferCanonicalBasis(normal);
    float anisotropy = DecodeGBufferAnisotropyStrength(mr);
    tangent          = basis[0];
    bitangent        = basis[1];
    if (anisotropy > 0.0)
    {
        float angle = mr.a * kGBufferPi;
        tangent     = normalize(cos(angle) * basis[0] + sin(angle) * basis[1]);
        bitangent   = cross(normal, tangent);
    }
    return anisotropy;
}

#endif
