#version 450
// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// ... and an image, sampled while it stays in the GENERAL layout, in the fragment shader.
layout(set = 0, binding = 1) uniform sampler2D image;
layout(location = 0) out vec4 color;
void main() { color = texelFetch(image, ivec2(0), 0); }
