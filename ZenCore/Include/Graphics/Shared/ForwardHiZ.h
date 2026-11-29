#ifndef ZEN_FORWARD_HIZ_H
#define ZEN_FORWARD_HIZ_H

// The furthest-depth pyramid is built in one dispatch. Each workgroup reduces the region of one texel
// of the group level; the last workgroup to finish reduces the levels above it.
#define ZEN_FORWARD_HIZ_MAX_LEVELS  16u
#define ZEN_FORWARD_HIZ_GROUP_LEVEL 6u
#define ZEN_FORWARD_HIZ_GROUP_SIZE  256u

#endif
