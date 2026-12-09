#ifndef ZEN_HYBRID_SAMPLING
#define ZEN_HYBRID_SAMPLING
const float HYBRID_PI = 3.141592653589793;
uint        HybridHash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
uint HybridPackSignedRGBE(vec3 value)
{
    float largest  = max(abs(value.x), max(abs(value.y), abs(value.z)));
    float exponent = clamp(ceil(log2(max(largest, 1e-30))), -126.0, 127.0);
    return packSnorm4x8(vec4(value * exp2(-exponent), exponent / 127.0));
}
vec3 HybridUnpackSignedRGBE(uint word)
{
    vec4 packed = unpackSnorm4x8(word);
    return packed.rgb * exp2(round(packed.w * 127.0));
}
// Burley, "Practical Hash-based Owen Scrambling" (JCGT 2020).
uint HybridOwenScramble(uint x, uint seed)
{
    x  = bitfieldReverse(x);
    x += seed;
    x ^= x * 0x6c50b47cu;
    x ^= x * 0xb82f1e52u;
    x ^= x * 0xc7afe638u;
    x ^= x * 0x8d22f6e6u;
    return bitfieldReverse(x);
}
uint HybridMorton(uvec2 p)
{
    p &= 0xffffu;
    p  = (p | (p << 8)) & 0x00ff00ffu;
    p  = (p | (p << 4)) & 0x0f0f0f0fu;
    p  = (p | (p << 2)) & 0x33333333u;
    p  = (p | (p << 1)) & 0x55555555u;
    return p.x | (p.y << 1);
}
uint HybridSobol1(uint index)
{
    uint result = 0u;
    for (uint v = 1u << 31; index != 0u; index >>= 1, v ^= v >> 1)
    {
        if ((index & 1u) != 0u)
        {
            result ^= v;
        }
    }
    return result;
}
uvec2 HybridPixelRotation(uvec2 pixel, uint dimension)
{
    // Per-pixel rotations are Owen-scrambled Sobol points in Morton order: every aligned
    // 2^k x 2^k pixel block holds a (0,2k,2)-net, so neighbors' samples stratify the
    // domain and the spatial filter averages blue-noise rather than white-noise error
    // (Ahmed and Wonka, "Screen-space blue-noise diffusion of Monte Carlo sampling error
    // via hierarchical ordering of pixels", 2020).
    uint seed  = HybridHash(dimension ^ 0x9e3779b9u);
    uint index = HybridOwenScramble(HybridMorton(pixel), seed);
    return uvec2(HybridOwenScramble(bitfieldReverse(index), HybridHash(seed ^ 0x68bc21ebu)),
                 HybridOwenScramble(HybridSobol1(index), HybridHash(seed ^ 0x02e5be93u)));
}
vec2 HybridSample(uvec2 pixel, uint sampleIndex, uint dimension)
{
    // Each pixel then follows the R2 sequence. Integer phase accumulation avoids loss of
    // the fractional sequence after many successful frames.
    uvec2 phase = HybridPixelRotation(pixel, dimension) + sampleIndex * uvec2(3242174889u, 2447445414u);
    return vec2(phase >> 8) / 16777216.0;
}
vec2 HybridSkySample(uvec2 pixel, uint sampleIndex, uint dimension)
{
    // A digital shift preserves the spatial net and stratifies every power-of-two temporal block.
    uvec2 phase = HybridPixelRotation(pixel, dimension) ^ uvec2(bitfieldReverse(sampleIndex), HybridSobol1(sampleIndex));
    return vec2(phase >> 8) / 16777216.0;
}
mat3 HybridBasis(vec3 n)
{
    vec3 t = normalize(cross(abs(n.z) < 0.999 ? vec3(0, 0, 1) : vec3(0, 1, 0), n));
    return mat3(t, cross(n, t), n);
}
float HybridHenyeyGreensteinPDF(float oneMinusCosine, float g)
{
    float width = 1.0 - g;
    float d     = width * width + 2.0 * g * oneMinusCosine;
    return width * (1.0 + g) / (4.0 * HYBRID_PI * d * sqrt(d));
}
vec3 HybridHenyeyGreensteinSample(vec3 axis, vec2 u, float g)
{
    // Compute 1-cos(theta) directly. For a small footprint, rounding the
    // cosine first collapses distinct central samples onto the light axis.
    float width          = 1.0 - g;
    float d              = 1.0 + g - 2.0 * g * u.x;
    float oneMinusCosine = min(2.0 * u.x * (1.0 + g - g * u.x) * width * width / (d * d), 2.0);
    float z              = 1.0 - oneMinusCosine;
    float r              = sqrt(oneMinusCosine * (2.0 - oneMinusCosine));
    return HybridBasis(axis) * vec3(r * cos(2.0 * HYBRID_PI * u.y), r * sin(2.0 * HYBRID_PI * u.y), z);
}
vec3 HybridCosineSample(vec3 normal, vec2 u, out float pdf)
{
    float r = sqrt(u.x), phi = 2.0 * HYBRID_PI * u.y;
    float z = sqrt(max(1.0 - u.x, 0.0));
    pdf     = z / HYBRID_PI;
    return HybridBasis(normal) * vec3(r * cos(phi), r * sin(phi), z);
}
// Heitz's isotropic GGX visible-normal sampling, including the projected-disk warp.
vec3 HybridGGXSample(vec3 normal, vec3 view, float roughness, vec2 u)
{
    precise mat3  basis  = HybridBasis(normal);
    precise vec3  v      = transpose(basis) * view;
    precise float alpha  = max(roughness * roughness, 0.0016);
    precise vec3  vhRaw  = vec3(alpha * v.xy, max(v.z, 1e-5));
    precise vec3  vh     = vhRaw / sqrt(dot(vhRaw, vhRaw));
    precise float lensq  = dot(vh.xy, vh.xy);
    precise vec3  t1     = lensq > 0.0 ? vec3(-vh.y, vh.x, 0) / sqrt(lensq) : vec3(1, 0, 0);
    precise vec3  t2     = cross(vh, t1);
    precise float radius = sqrt(u.x);
    precise float phi    = 2.0 * HYBRID_PI * u.y;
    precise float x      = radius * cos(phi);
    precise float y      = radius * sin(phi);
    precise float s      = 0.5 * (1.0 + vh.z);
    precise float yDisk  = (1.0 - s) * sqrt(max(1.0 - x * x, 0.0)) + s * y;
    precise float zDisk  = sqrt(max(1.0 - x * x - yDisk * yDisk, 0.0));
    precise vec3  nh     = x * t1 + yDisk * t2 + zDisk * vh;
    precise vec3  hRaw   = vec3(alpha * nh.xy, max(0.0, nh.z));
    precise vec3  h      = basis * (hRaw / sqrt(dot(hRaw, hRaw)));
    precise vec3  dir    = reflect(-view, h);
    return dir;
}
float HybridSmithG1(float cosine, float alpha)
{
    precise float a2 = alpha * alpha;
    precise float g1 = cosine > 0.0 ? 2.0 * cosine / (cosine + sqrt(a2 + (1.0 - a2) * cosine * cosine)) : 0.0;
    return g1;
}
const uint HYBRID_SPECULAR_CANDIDATES = 16u;
// Samples the environment-specular lobe f*cos over the upper hemisphere of n, which is the
// domain of the prefiltered map and the split-sum terms. With separable Smith masking the
// visible-normal density is f*cos/G1(l), so a candidate is accepted with probability G1(l).
// Directions below n are outside that integral; counting them as blocked would leave S<1 on
// an unoccluded rough surface. The bounded loop falls back to its first above-horizon
// candidate (at most 0.3% of samples, at roughness 1 and normal incidence).
vec3 HybridSpecularDirection(vec3 normal, vec3 view, float roughness, uvec2 pixel, uint sampleIndex, uint dimension)
{
    float alpha     = max(roughness * roughness, 0.0016);
    vec3  direction = normal, fallback = normal;
    bool  found = false;
    for (uint k = 0u; k < HYBRID_SPECULAR_CANDIDATES; ++k)
    {
        // Rejection requires independent dimensions. Two rotated R2 sequences have the same
        // per-frame increment, so using another rotation's x for acceptance correlates it with
        // the candidate and biases the lobe. Preserve the stratified first candidate, then use
        // independent counter hashes for acceptance and retries.
        uint seed    = HybridHash(HybridMorton(pixel) ^ HybridHash(sampleIndex) ^ HybridHash(dimension + k));
        vec2 u       = k == 0u ? HybridSample(pixel, sampleIndex, dimension)
                               : vec2(uvec2(HybridHash(seed ^ 0x68bc21ebu), HybridHash(seed ^ 0x02e5be93u)) >> 8) / 16777216.0;
        direction    = HybridGGXSample(normal, view, roughness, u);
        float cosine = dot(normal, direction);
        if (cosine <= 0.0)
        {
            continue;
        }
        if (float(HybridHash(seed ^ 0x9e3779b9u) >> 8) / 16777216.0 < HybridSmithG1(cosine, alpha))
        {
            return direction;
        }
        fallback = found ? fallback : direction;
        found    = true;
    }
    return found ? fallback : direction - 2.0 * dot(normal, direction) * normal;
}
float HybridSmithG1Aniso(vec3 wLocal, vec2 alpha)
{
    precise float nz = max(wLocal.z, 1e-5);
    precise float ax = alpha.x * wLocal.x;
    precise float ay = alpha.y * wLocal.y;
    precise float g1 = wLocal.z > 0.0 ? 2.0 * nz / (nz + sqrt(nz * nz + ax * ax + ay * ay)) : 0.0;
    return g1;
}
// Dupuy & Benyoub (2023) spherical-cap anisotropic GGX VNDF sampling in local (T, B, N) space
// (alpha.x = at, alpha.y = ab), free of polar singularities around V == N.
vec3 HybridGGXAnisoSample(vec3 normal, vec3 tangent, vec3 bitangent, vec3 view, vec2 alpha, vec2 u)
{
    precise vec3  vLocal   = vec3(dot(view, tangent), dot(view, bitangent), max(dot(view, normal), 1e-5));
    precise vec3  wi       = normalize(vec3(alpha.x * vLocal.x, alpha.y * vLocal.y, vLocal.z));
    precise float phi      = 2.0 * HYBRID_PI * u.y;
    precise float z        = fma(1.0 - clamp(u.x, 0.0, 0.999999), 1.0 + wi.z, -wi.z);
    precise float sinTheta = sqrt(clamp(1.0 - z * z, 0.0, 1.0));
    precise vec3  c        = vec3(sinTheta * cos(phi), sinTheta * sin(phi), z);
    precise vec3  wm       = c + wi;
    precise vec3  hLocal   = normalize(vec3(alpha.x * wm.x, alpha.y * wm.y, max(0.0, wm.z)));
    precise vec3  h        = normalize(tangent * hLocal.x + bitangent * hLocal.y + normal * hLocal.z);
    return reflect(-view, h);
}
// Anisotropic counterpart to HybridSpecularDirection: 1-spp VNDF draw with separable Smith G1(L)
// acceptance, stratified across pixels and frames via Owen-scrambled Sobol + R2.
vec3 HybridAnisoSpecularDirection(vec3  normal,
                                  vec3  tangent,
                                  vec3  bitangent,
                                  vec3  view,
                                  vec2  alpha,
                                  uvec2 pixel,
                                  uint  sampleIndex,
                                  uint  dimension)
{
    vec2 clampedAlpha = clamp(alpha, vec2(0.0016), vec2(1.0));
    vec3 direction = normal, fallback = normal;
    bool found = false;
    for (uint k = 0u; k < HYBRID_SPECULAR_CANDIDATES; ++k)
    {
        uint seed = HybridHash(HybridMorton(pixel) ^ HybridHash(sampleIndex) ^ HybridHash(dimension + k));
        vec2 u    = k == 0u ? HybridSample(pixel, sampleIndex, dimension)
                            : vec2(uvec2(HybridHash(seed ^ 0x68bc21ebu), HybridHash(seed ^ 0x02e5be93u)) >> 8) / 16777216.0;
        direction = HybridGGXAnisoSample(normal, tangent, bitangent, view, clampedAlpha, u);
        float nl  = dot(normal, direction);
        if (nl <= 0.0)
        {
            continue;
        }
        vec3 lLocal = vec3(dot(direction, tangent), dot(direction, bitangent), nl);
        if (float(HybridHash(seed ^ 0x9e3779b9u) >> 8) / 16777216.0 < HybridSmithG1Aniso(lLocal, clampedAlpha))
        {
            return direction;
        }
        fallback = found ? fallback : direction;
        found    = true;
    }
    return found ? fallback : direction - 2.0 * dot(normal, direction) * normal;
}
// Keep shading-normal reflections above the geometric triangle plane so curved or
// normal-mapped silhouettes trace along the horizon instead of self-occluding.
vec3 HybridClampReflectionDirection(vec3 direction, vec3 geometric)
{
    const float kMinCosine = 1e-3;
    float       cosine     = dot(direction, geometric);
    if (cosine < kMinCosine)
    {
        vec3  lifted = direction + geometric * (kMinCosine - cosine);
        float lenSq  = dot(lifted, lifted);
        direction    = lenSq > 1e-12 ? lifted * inversesqrt(lenSq) : geometric;
    }
    return direction;
}
#endif
