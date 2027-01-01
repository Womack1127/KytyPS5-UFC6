// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

// Detile straight into the image (KYTY_DETILE_DIRECT): as gpu_tiler_common.inc with TILE == 0,
// but each element goes to a raw-integer storage view of the destination image (R8/R16/R32/
// RG32/RGBA32 UINT by ELEMENT_BYTES) instead of a linear buffer the image is then copied from.
// One 2D level and layer; the caller checks that (TileManager::DetileToImage).
layout(local_size_x = 8, local_size_y = 8) in;

layout(set = 0, binding = 0, std430) readonly buffer Input { uint data[]; } input_buffer;
layout(set = 0, binding = 1) uniform writeonly uimage2D output_image;

layout(set = 0, binding = 2, std140) uniform Push {
	uint src_base;
	uint dst_base;
	uint width;
	uint height;
	uint depth;
	uint surface_z;
	uint pitch_bytes;
	uint slice_bytes;
	uint blocks_per_row;
	uint blocks_per_slice;
	uint tail_x;
	uint tail_y;
	uint tail;
	uint color_transform;
} params;

#include "gpu_tiler_color.inc"

void main() {
	uvec3 p = gl_GlobalInvocationID;
	if (p.x >= params.width || p.y >= params.height) {
		return;
	}
	uvec3 extent  = block_extent();
	uvec3 swizzle = p;
	uvec3 block   = uvec3(0);
	if (params.tail != 0) {
		swizzle.xy += uvec2(params.tail_x, params.tail_y);
	} else {
		block = p / extent;
	}
	uint block_index = block.y * params.blocks_per_row + block.x;
	uint src = params.src_base + block_index * BLOCK_BYTES +
	           block_offset(uvec3(swizzle.xy, params.surface_z));
	uvec4 value = uvec4(0u);
	if (ELEMENT_BYTES < 4u) {
		uint mask = ELEMENT_BYTES == 1u ? 0xffu : 0xffffu;
		value.x   = (input_buffer.data[src >> 2] >> ((src & 3u) * 8u)) & mask;
	} else {
		value.x = input_buffer.data[src >> 2];
		if (ELEMENT_BYTES >= 8u) value.y = input_buffer.data[(src >> 2) + 1u];
		if (ELEMENT_BYTES >= 16u) {
			value.z = input_buffer.data[(src >> 2) + 2u];
			value.w = input_buffer.data[(src >> 2) + 3u];
		}
		if (ELEMENT_BYTES <= 8u && params.color_transform != 0u) {
			value.xy = transform_color(value.xy, params.color_transform, true);
		}
	}
	imageStore(output_image, ivec2(p.xy), value);
}
