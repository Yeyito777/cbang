// The tank behind the water. Edit while it runs, then `cbang apply`.

struct U { time: f32, width: f32, height: f32, count: f32 };   // count: the season, 0..1
@group(0) @binding(0) var<uniform> u: U;

@vertex fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -3.0), vec2f(3.0, 1.0), vec2f(-1.0, 1.0));
    return vec4f(p[i], 0.0, 1.0);
}

@fragment fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    let uv = pos.xy / vec2f(u.width, u.height);
    let top = vec3f(0.05, 0.06, 0.10);
    let bottom = vec3f(0.10, 0.11, 0.16);
    var c = mix(top, bottom, uv.y);
    let d = uv - vec2f(0.5, 0.35);
    c *= 1.0 - 0.6 * dot(d, d);
    // faint tiles on the back wall
    let g = abs(fract(pos.xy / 48.0) - 0.5);
    c += vec3f(0.012) * step(0.47, max(g.x, g.y));
    // the season tints the light: fresh spring, warm summer, amber autumn, cold winter
    let s = u.count;
    let spring = vec3f(0.98, 1.02, 1.0);
    let summer = vec3f(1.06, 1.03, 0.94);
    let autumn = vec3f(1.08, 0.97, 0.88);
    let winter = vec3f(0.90, 0.96, 1.10);
    var tint = mix(spring, summer, smoothstep(0.1, 0.3, s));
    tint = mix(tint, autumn, smoothstep(0.4, 0.6, s));
    tint = mix(tint, winter, smoothstep(0.7, 0.85, s));
    tint = mix(tint, spring, smoothstep(0.95, 1.0, s));
    return vec4f(c * tint, 1.0);
}
