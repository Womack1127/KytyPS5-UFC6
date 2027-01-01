// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
#version 450
#extension GL_GOOGLE_include_directive : require

// The menus, the HUD and the text as a picture of their own (uiKeep.h), which NVIDIA's frame generation puts over
// the frames it makes (color times alpha, and alpha).

#include "ui_keep.inc"

layout(location = 0) out vec4 color;

void main() {
	const ivec2 p = ivec2(gl_FragCoord.xy);
	color = InPicture(p) && texelFetch(mask, p, 0).r >= KEEP ? vec4(texelFetch(picture, p, 0).rgb, 1.0) : vec4(0.0);
}
