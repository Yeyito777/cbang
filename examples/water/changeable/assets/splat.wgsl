// One soft blob per particle, added into the field texture.
// Red: how much water. Green: how much of it is moving fast (foam).

struct V {
    @builtin(position) pos: vec4f,
    @location(0) uv: vec2f,
    @location(1) speed: f32,
};

@vertex fn vs_main(@builtin(vertex_index) i: u32, @location(0) p: vec2f, @location(1) s: f32) -> V {
    var corners = array<vec2f, 6>(
        vec2f(-1.0, -1.0), vec2f(1.0, -1.0), vec2f(1.0, 1.0),
        vec2f(-1.0, -1.0), vec2f(1.0, 1.0), vec2f(-1.0, 1.0));
    var o: V;
    o.pos = vec4f(p, 0.0, 1.0);
    o.uv = corners[i % 6u];
    o.speed = s;
    return o;
}

@fragment fn fs_main(v: V) -> @location(0) vec4f {
    let d2 = dot(v.uv, v.uv);
    let algae = v.speed >= 21.0 && v.speed < 22.0;   // algae is water too
    if (d2 > 1.0 || (v.speed >= 2.0 && !algae)) { discard; }     // lava and stone go to splat_lava.wgsl
    let k = 1.0 - d2;
    let w = 0.24 * k * k * k;
    return vec4f(w, select(w * v.speed, 0.0, algae), 0.0, 1.0);
}
