#pragma once

#define MM3_WALL_BLOCKS 25
#define MM3_WALL_LIGHT_BATCHES 320
#define MM3_WALL_LIGHT_BASE 0x22A8
#define MM3_WALL_QUEUE_BYTES (MM3_WALL_LIGHT_BASE + MM3_WALL_LIGHT_BATCHES * 0x78)

/* The allocator has distinct capacities for the opaque and blended streams. */
void mm3_wall_refused(unsigned stream);
