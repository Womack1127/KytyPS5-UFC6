// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Shared by ui_keep_find.comp, ui_keep_restore.comp and ui_keep_layer.frag (uiKeep.cpp).

const float KEEP  = 0.5;         // mask value from which a pixel counts as a menu, HUD or text
const float STILL = 3.0 / 255.0; // changes below this are none

const uint FLAG_FIRST   = 1u; // no frame before this one
const uint FLAG_NO_STEP = 2u; // the motion vectors do not span the step from the frame before

layout(binding = 0) uniform sampler2D picture; // the finished frame, as it goes to the screen
layout(binding = 1) uniform sampler2D before;  // the one shown before it
layout(binding = 2) uniform sampler2D motion_vectors;
layout(binding = 3) uniform sampler2D mask;

layout(push_constant) uniform Constants {
	uvec2 extent;       // of the screen
	ivec2 origin;       // the game's picture on it (black bars around it)
	uvec2 size;
	vec2  motion_scale; // motion vector units to screen pixels
	uvec2 motion_size;  // the part of the motion vector image in use
	uint  flags;
	uint  pad;
} k;

bool InPicture(ivec2 p) {
	return all(greaterThanEqual(p, k.origin)) && all(lessThan(p, k.origin + ivec2(k.size)));
}

// From this frame to the one before it, in screen pixels.
vec2 MotionAt(vec2 p) {
	const vec2  at    = (p + 0.5 - vec2(k.origin)) / vec2(k.size) * vec2(k.motion_size);
	const ivec2 texel = clamp(ivec2(at), ivec2(0), ivec2(k.motion_size) - 1);
	const vec2  value = texelFetch(motion_vectors, texel, 0).rg * k.motion_scale;
	return any(isnan(value)) || any(isinf(value)) ? vec2(0.0) : value;
}

vec2 Uv(vec2 p) {
	const vec2 low = vec2(k.origin) + 0.5;
	return clamp(p + 0.5, low, low + vec2(k.size) - 1.0) / vec2(k.extent);
}

vec3 Picture(vec2 p) {
	return textureLod(picture, Uv(p), 0.0).rgb;
}

vec3 Before(vec2 p) {
	return textureLod(before, Uv(p), 0.0).rgb;
}
