#version 450
layout(location = 0) out vec4 outColor;
layout(push_constant) uniform ScrimPC {
    float inv_w;
    float inv_h;
    float opacity;
    float preset_packed;
} pc;

float radial(vec2 uv, vec2 center, vec2 radii) {
    vec2 d = (uv - center) / radii;
    return clamp(1.0 - dot(d, d), 0.0, 1.0);
}

void main() {
    vec2 uv = gl_FragCoord.xy * vec2(pc.inv_w, pc.inv_h);
    float half_mode = step(8.0, pc.preset_packed);
    int preset = int(pc.preset_packed - half_mode * 10.0 + 0.5);

    vec3 col = vec3(0.0);
    if (preset == 0) {
        /* Octagon Arena (Mockup style: dark slate gradient + red/blue/green spotlights + cage diamond mesh) */
        vec3 top_c = vec3(0.008, 0.011, 0.022);
        vec3 mid_c = vec3(0.015, 0.022, 0.042);
        vec3 bot_c = vec3(0.005, 0.007, 0.014);
        col = uv.y < 0.5 ? mix(top_c, mid_c, uv.y * 2.0) : mix(mid_c, bot_c, (uv.y - 0.5) * 2.0);
        float r_spot = pow(radial(uv, vec2(0.50, 0.34), vec2(0.52, 0.48)), 1.6);
        float b_spot = pow(radial(uv, vec2(0.22, 0.78), vec2(0.42, 0.45)), 1.8);
        float g_spot = pow(radial(uv, vec2(0.78, 0.72), vec2(0.42, 0.45)), 1.8);
        col += vec3(0.24, 0.022, 0.032) * r_spot;
        col += vec3(0.020, 0.075, 0.240) * b_spot;
        col += vec3(0.014, 0.110, 0.045) * g_spot;
        float d1 = abs(fract((gl_FragCoord.x + gl_FragCoord.y) / 28.0) - 0.5);
        float d2 = abs(fract((gl_FragCoord.x - gl_FragCoord.y) / 28.0) - 0.5);
        float mesh = smoothstep(0.055, 0.015, min(d1, d2));
        col += vec3(0.035, 0.040, 0.055) * mesh;
    } else if (preset == 1) {
        /* Fight Night Broadcast (Deep navy studio + red/blue dual corner spotlights + scanlines) */
        col = mix(vec3(0.006, 0.014, 0.038), vec3(0.003, 0.005, 0.012), uv.y);
        col += vec3(0.018, 0.110, 0.300) * pow(radial(uv, vec2(0.20, 0.30), vec2(0.48, 0.55)), 1.6);
        col += vec3(0.260, 0.020, 0.035) * pow(radial(uv, vec2(0.82, 0.30), vec2(0.48, 0.55)), 1.6);
        float scan = step(0.5, fract(gl_FragCoord.y * 0.25));
        col *= mix(0.88, 1.0, scan);
    } else if (preset == 2) {
        /* Championship Gold (Warm obsidian + gold radial crown spotlight + diagonal diamond sheen) */
        col = mix(vec3(0.014, 0.010, 0.004), vec3(0.004, 0.003, 0.002), uv.y);
        col += vec3(0.280, 0.170, 0.022) * pow(radial(uv, vec2(0.50, 0.22), vec2(0.55, 0.50)), 1.7);
        float d1 = abs(fract((gl_FragCoord.x + gl_FragCoord.y) / 36.0) - 0.5);
        float d2 = abs(fract((gl_FragCoord.x - gl_FragCoord.y) / 36.0) - 0.5);
        col += vec3(0.045, 0.032, 0.008) * smoothstep(0.05, 0.015, min(d1, d2));
    } else if (preset == 3) {
        /* Carbon Mesh (Matte carbon-fiber weave + soft top arena vignette) */
        col = mix(vec3(0.014, 0.016, 0.022), vec3(0.005, 0.006, 0.008), uv.y);
        vec2 cell = floor(gl_FragCoord.xy / 6.0);
        float weave = mod(cell.x + cell.y, 2.0);
        col += vec3(0.012, 0.014, 0.018) * weave;
        col += vec3(0.035, 0.045, 0.065) * pow(radial(uv, vec2(0.50, 0.18), vec2(0.55, 0.42)), 1.8);
    } else {
        /* Pure Black */
        col = vec3(0.0);
    }

    float a = pc.opacity;
    if (half_mode > 0.5) {
        a *= smoothstep(0.62, 0.36, uv.y);
    }
    outColor = vec4(col, a);
}
