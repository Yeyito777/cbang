// Lava and stone in the dirt's pixel style: one colour per 3-pixel block
// from a flat palette. Lava flickers block by block and crusts over as it
// cools; stone is speckled obsidian. Hot lava lights up the blocks around it.

struct U { time: f32, width: f32, height: f32, count: f32 };
@group(0) @binding(0) var<uniform> u: U;
@group(0) @binding(1) var field: texture_2d<f32>;
@group(0) @binding(2) var samp: sampler;

@vertex fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -3.0), vec2f(3.0, 1.0), vec2f(-1.0, 1.0));
    return vec4f(p[i], 0.0, 1.0);
}

const T: f32 = 0.13;
const P: f32 = 3.0;

fn hash(v: vec2f) -> f32 {
    return fract(sin(dot(v, vec2f(12.9898, 78.233))) * 43758.5453);
}

@fragment fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    let size = vec2f(u.width, u.height);
    let cell = floor(pos.xy / P);
    let at = (cell * P + 0.5 * P) / size;
    let c = textureSample(field, samp, at);
    let above = textureSample(field, samp, at - vec2f(0.0, P / u.height));
    let total = c.r + c.g;
    let h = hash(cell);

    if (total < T) {
        // glow: a few dim blocks around hot lava
        if (c.b > 0.02 && h > 0.45) { return vec4f(0.85, 0.30, 0.05, 0.22); }
        discard;
    }

    if (c.r > c.g) {
        let heatv = clamp(c.b / max(c.r, 0.0001), 0.0, 1.0);
        let flick = hash(cell + vec2f(floor(u.time * 3.0 + h * 3.0), 7.0));
        var col = vec3f(0.88, 0.32, 0.05);
        if (flick > 0.55) { col = vec3f(1.0, 0.55, 0.10); }
        if (flick > 0.88) { col = vec3f(1.0, 0.85, 0.30); }
        if (above.r + above.g < T) { col = vec3f(1.0, 0.80, 0.28); }
        if (h > 0.35 + 0.65 * heatv) { col = vec3f(0.33, 0.09, 0.04); }   // crust as it cools
        return vec4f(col, 1.0);
    }

    var col = vec3f(0.12, 0.10, 0.16);
    if (h > 0.6) { col = vec3f(0.17, 0.14, 0.22); }
    if (h > 0.93) { col = vec3f(0.32, 0.27, 0.40); }
    if (above.r + above.g < T) { col = vec3f(0.24, 0.20, 0.31); }
    let hot = clamp(c.b / max(c.g, 0.0001), 0.0, 1.0);    // heat.cbang: hot stone glows in its cracks
    if (hot > 0.04) {
        let crack = hash(floor(cell / 2.0) + vec2f(3.0, 11.0));
        if (crack < 0.15 + 0.6 * hot && h < 0.5 + 0.5 * hot) {
            col = mix(vec3f(0.40, 0.07, 0.04), vec3f(1.0, 0.50, 0.10), hot);
        } else {
            col = mix(col, vec3f(0.36, 0.11, 0.07), hot * 0.6);
        }
    }
    return vec4f(col, 1.0);
}
