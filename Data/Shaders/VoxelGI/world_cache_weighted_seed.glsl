// Confidence counts resolved observations and discounts both normal variation inside the cell
// and disagreement with this receiver. A coarser parent contributes at half confidence.
float WorldWeightedSeed(vec3 position, vec3 geometric, vec3 normal, out vec3 seed)
{
    float confidence = 0.0;
    seed             = vec3(0);
    if (GI_CACHE_RECORDS <= WORLD_NORMAL_RECORD)
    {
        return confidence;
    }
    int level = WorldLevel(position);
    for (int offset = 0; offset <= 1; ++offset)
    {
        uint slot = WorldFind(position, geometric, level + offset, ivec3(0));
        if (slot != 0xffffffffu)
        {
            uvec4 record     = cacheResolved[slot * GI_CACHE_RECORDS + WORLD_SEED_RECORD];
            vec3  meanNormal = CacheUnpack(cacheResolved[slot * GI_CACHE_RECORDS + WORLD_NORMAL_RECORD]) * 2.0 - 1.0;
            float agreement  = smoothstep(.5, 1.0, dot(meanNormal, normal));
            float weight     = min(float(record.z) / 32.0, 1.0) * agreement / float(1 + offset);
            if (weight > confidence)
            {
                confidence = weight;
                seed       = CacheUnpack(record) * uintBitsToFloat(worldCache.lightCount.z);
            }
            if (confidence >= .5)
            {
                break;
            }
        }
    }
    return confidence;
}
