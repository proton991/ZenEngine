// Scratch records are reused between chunks, while the scheduler indexes the entire ray list.
layout(std140, set = 1, binding = 156) uniform uProbeCacheChunk
{
    uvec4 cacheChunk; // global ray index at the start of the chunk
};
