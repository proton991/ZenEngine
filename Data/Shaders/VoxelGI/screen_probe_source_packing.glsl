// R32_UINT samples supply one in the missing alpha channel. The four-channel
// format writes zero, UINT_MAX or RGB8 with an explicit fractional marker there.
uvec4 SourceVisibilityChannels(uvec4 stored)
{
    return stored.a == 1u ? uvec4(notEqual(uvec4(stored.r) & uvec4(1, 2, 4, 8), uvec4(0))) * 0xffffffffu : stored;
}
