#version 450
// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// A draw that reads what compute dispatches write: a storage buffer in the vertex shader ...
layout(set = 0, binding = 0) readonly buffer B { vec4 position[]; };
layout(location = 0) in vec4 vertex; // (the same buffer again, as a vertex buffer)
void main() { gl_Position = position[gl_VertexIndex] + vertex; }
