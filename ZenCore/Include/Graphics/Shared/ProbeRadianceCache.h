#ifndef ZEN_PROBE_RADIANCE_CACHE_CONSTANTS
#define ZEN_PROBE_RADIANCE_CACHE_CONSTANTS

#define ZEN_PROBE_CACHE_SIDE           48u
#define ZEN_PROBE_CACHE_LEVELS         4u
#define ZEN_PROBE_CACHE_LEVEL_CELLS    (ZEN_PROBE_CACHE_SIDE * ZEN_PROBE_CACHE_SIDE * ZEN_PROBE_CACHE_SIDE)
#define ZEN_PROBE_CACHE_GRID_CELLS     (ZEN_PROBE_CACHE_LEVELS * ZEN_PROBE_CACHE_LEVEL_CELLS)
#define ZEN_PROBE_CACHE_MAX_CAPACITY   16384u
#define ZEN_PROBE_CACHE_RAYS_PER_CHUNK 262144u
#define ZEN_PROBE_CACHE_CHUNKS(slots)  (((slots) + 4095u) / 4096u)
// Four chunks, each with VkTraceRaysIndirectCommandKHR then VkDispatchIndirectCommand.
#define ZEN_PROBE_CACHE_DISPATCH_WORDS      24u
#define ZEN_PROBE_CACHE_PREFETCH_COUNT_WORD 8u
// Counters, priority histogram and group prefix sums; followed by two eviction orders, missing cells,
// per-slot scheduling tickets, and one job per 64 rays. Up to one coarse job per allocated slot.
#define ZEN_PROBE_CACHE_WORK_HEADER       (128u + 2u * (ZEN_PROBE_CACHE_MAX_CAPACITY / 64u))
#define ZEN_PROBE_CACHE_WORK_WORDS(slots) (ZEN_PROBE_CACHE_WORK_HEADER + 5u * (slots))

#endif
