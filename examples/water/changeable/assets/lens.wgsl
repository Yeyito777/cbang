// The info lens (lens.cbang): the overlay views and the inspector's box.
// s: -2 dims the tank, -3 is the gold box round the inspected particle,
// -1 a particle the view says nothing about (faint grey), and s >= 0 is a
// colour, 0xRRGGBB, for a particle: a blocky disc, speckled in 3-pixel blocks.

struct V {
    @builtin(position) pos: vec4f,
    @location(0) uv: vec2f,
    @location(1) @interpolate(flat) s: f32,
};

@vertex fn vs_main(@builtin(vertex_index) i: u32, @location(0) p: vec2f, @location(1) s: f32) -> V {
    var corners = array<vec2f, 6>(
        vec2f(-1.0, -1.0), vec2f(1.0, -1.0), vec2f(1.0, 1.0),
        vec2f(-1.0, -1.0), vec2f(1.0, 1.0), vec2f(-1.0, 1.0));
    var o: V;
    o.pos = vec4f(p, 0.0, 1.0);
    o.uv = corners[i % 6u];
    o.s = s;
    return o;
}

fn hash(v: vec2f) -> f32 {
    return fract(sin(dot(v, vec2f(12.9898, 78.233))) * 43758.5453);
}

@fragment fn fs_main(v: V) -> @location(0) vec4f {
    if (v.s < -1.5 && v.s > -2.5) { return vec4f(0.02, 0.03, 0.06, 0.62); }
    let q = floor(v.uv * 4.0) / 4.0;
    if (v.s < -2.5) {
        let e = max(abs(v.uv.x), abs(v.uv.y));
        if (e < 0.82) { discard; }
        let corner = abs(v.uv.x) > 0.5 && abs(v.uv.y) > 0.5;
        if (!corner) { discard; }
        return vec4f(1.0, 0.83, 0.35, 1.0);
    }
    if (dot(q, q) > 0.42) { discard; }
    if (v.s < 0.0) { return vec4f(0.13, 0.14, 0.18, 0.55); }     // dark, so overlaps do not fog
    let c = u32(v.s + 0.5);
    var rgb = vec3f(f32((c >> 16u) & 255u), f32((c >> 8u) & 255u), f32(c & 255u)) / 255.0;
    rgb *= 0.86 + 0.18 * hash(floor(v.pos.xy / 3.0));
    return vec4f(rgb, 0.93);
}
