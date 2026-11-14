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
    let muddy = v.speed >= 70.95 && v.speed < 72.0;  // water carrying silt (rivers.cbang): blue holds the silt
    let murky = v.speed >= 85.0 && v.speed < 86.0;   // water out of oxygen (microbes.cbang): blue up to 0.1 of red
    if (d2 > 1.0 || (v.speed >= 2.0 && !algae && !muddy && !murky)) { discard; }
    if (murky) {
        let zk = 1.0 - d2;
        let zw = 0.24 * zk * zk * zk;
        return vec4f(zw, 0.0, zw * 0.1 * (v.speed - 85.0) / 0.9, 1.0);
    }
    if (muddy) {
        let mk = 1.0 - d2;
        let mw = 0.24 * mk * mk * mk;
        return vec4f(mw, mw * (v.speed - 71.0), mw, 1.0);
    }     // lava and stone go to splat_lava.wgsl
    let k = 1.0 - d2;
    let w = 0.24 * k * k * k;
    return vec4f(w, select(w * v.speed, 0.0, algae), 0.0, 1.0);
}
