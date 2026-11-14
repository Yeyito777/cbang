// Lava and stone particles as soft blobs into the second field.
// Red: lava. Green: stone. Blue: lava times its heat.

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
    if (d2 > 1.0 || v.speed < 2.0 || v.speed >= 5.0) { discard; }   // water and dirt are drawn elsewhere
    let k = 1.0 - d2;
    let w = 0.24 * k * k * k;
    if (v.speed >= 3.5) { return vec4f(0.0, w, w * (v.speed - 4.0), 1.0); }   // blue: how hot the stone is (heat.cbang)
    return vec4f(w, 0.0, w * (v.speed - 2.0), 1.0);
}
