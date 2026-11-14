// Water in the same pixel style as the dirt: the field is read once per
// 3-pixel block and coloured from a small flat palette. The top block of
// the surface is light, the one below it mid, the body darker with depth,
// with a few blocks glinting and foam where the water moves fast.

struct U { time: f32, width: f32, height: f32, count: f32 };
@group(0) @binding(0) var<uniform> u: U;
@group(0) @binding(1) var field: texture_2d<f32>;
@group(0) @binding(2) var samp: sampler;

@vertex fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -3.0), vec2f(3.0, 1.0), vec2f(-1.0, 1.0));
    return vec4f(p[i], 0.0, 1.0);
}

const T: f32 = 0.13;
const P: f32 = 3.0;                 // pixel block size, as the dirt's

fn hash(v: vec2f) -> f32 {
    return fract(sin(dot(v, vec2f(12.9898, 78.233))) * 43758.5453);
}

@fragment fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    let size = vec2f(u.width, u.height);
    let cell = floor(pos.xy / P);
    let at = (cell * P + 0.5 * P) / size;
    let c = textureSample(field, samp, at);
    let up1 = textureSample(field, samp, at - vec2f(0.0, P / u.height)).r;
    let up2 = textureSample(field, samp, at - vec2f(0.0, 2.0 * P / u.height)).r;
    if (c.r < T) { discard; }

    let h = hash(cell);
    var col = vec3f(0.11, 0.35, 0.68);
    if (c.r > 0.7) { col = vec3f(0.09, 0.28, 0.58); }
    if (h > 0.82) { col *= 1.12; }
    let glint = hash(cell + vec2f(floor(u.time * 2.0), 0.0));
    if (glint > 0.985) { col = vec3f(0.45, 0.75, 0.98); }
    if (up2 < T) { col = vec3f(0.20, 0.52, 0.88); }
    if (up1 < T) { col = vec3f(0.50, 0.82, 1.0); }
    let foam = c.g / max(c.r, 0.0001);
    if (foam > 0.45 && h > 0.35) { col = vec3f(0.84, 0.94, 1.0); }
    let silt = clamp(c.b / max(c.r, 0.0001), 0.0, 1.0);   // muddy water, from rivers.cbang
    if (silt > 0.12) {
        let brown = select(vec3f(0.50, 0.36, 0.18), vec3f(0.60, 0.45, 0.24), h > 0.6);
        col = mix(col, brown, min(silt * 1.5, 0.85));
    }
    if (silt <= 0.12 && silt > 0.006) {                    // out of oxygen (microbes.cbang): murky green-brown
        let murk = clamp(silt / 0.1, 0.0, 1.0);
        col = mix(col, vec3f(0.25, 0.30, 0.13) * (0.85 + 0.3 * h) * select(1.0, 1.4, up1 < T), murk * 0.8);
    }
    return vec4f(col, 0.88);
}
