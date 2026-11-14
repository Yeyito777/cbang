// The background. Edit this file while the game runs, then `cbang apply`:
// if it compiles it replaces the running shader, if not the old one stays.

struct U { time: f32, width: f32, height: f32, pad: f32 };
@group(0) @binding(0) var<uniform> u: U;

// one triangle that covers the whole screen
@vertex fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -3.0), vec2f(3.0, 1.0), vec2f(-1.0, 1.0));
    return vec4f(p[i], 0.0, 1.0);
}

@fragment fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    let uv = pos.xy / vec2f(u.width, u.height);
    let t = u.time;
    let v = sin(uv.x * 9.0 + t) + sin(uv.y * 7.0 - t * 0.7) + sin((uv.x + uv.y) * 5.0 + t * 0.4);
    let glow = 0.5 + 0.5 * sin(v * 1.6);
    return vec4f(0.03 + 0.10 * glow, 0.02 + 0.05 * glow, 0.10 + 0.22 * glow, 1.0);
}
