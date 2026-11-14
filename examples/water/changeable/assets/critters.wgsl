// Creatures (creatures.cbang), drawn after the water so fish show through it:
// pixel-art sprites in blocks, mirrored to face left. Render code s:
// 50 + 2 * species (0 rabbit, 1 fish, 2 fox, 3 hawk) + 1 if facing right,
// + 0.2 * frame + 0.1 if young + 0.4 if under water. Everything else is
// skipped in the vertex shader.

struct V {
    @builtin(position) pos: vec4f,
    @location(0) uv: vec2f,
    @location(1) kind: f32,
    @location(2) @interpolate(flat) id: u32,
};

@vertex fn vs_main(@builtin(vertex_index) i: u32, @location(0) p: vec2f, @location(1) s: f32) -> V {
    var corners = array<vec2f, 6>(
        vec2f(-1.0, -1.0), vec2f(1.0, -1.0), vec2f(1.0, 1.0),
        vec2f(-1.0, -1.0), vec2f(1.0, 1.0), vec2f(-1.0, 1.0));
    var o: V;
    o.pos = vec4f(p, 0.0, 1.0);
    if (s < 49.9 || s >= 59.99) { o.pos = vec4f(-9.0, -9.0, 0.0, 1.0); }   // not a creature: nothing to draw
    o.uv = corners[i % 6u];
    o.kind = s;
    o.id = i / 6u;
    return o;
}

fn hash(v: vec2f) -> f32 {
    return fract(sin(dot(v, vec2f(12.9898, 78.233))) * 43758.5453);
}

// Creatures (creatures.cbang): sprites in blocks, 2 bits a pixel (0 clear, 1 body,
// 2 dark, 3 light), facing right; two frames each of rabbit, fish, fox, hawk.
fn critter(i: u32) -> u32 {
    var t = array<u32, 64>(
        1114112u, 1114112u, 1392640u, 6635856u, 5592404u, 1398103u, 382292u, 41064u,
        1310720u, 327680u, 1392640u, 6640980u, 5592407u, 1529172u, 589850u, 0u,
        5376u, 87361u, 365909u, 349525u, 262081u, 3840u, 0u, 0u,
        5376u, 87360u, 365909u, 349525u, 262080u, 3841u, 0u, 0u,
        17825792u, 22020096u, 106168320u, 156565519u, 16078172u, 3495248u, 1310800u, 2621600u,
        17825792u, 22020096u, 106168320u, 156565564u, 16078192u, 3495248u, 1114388u, 8423432u,
        8u, 131168u, 148800u, 21760u, 652628u, 3994885u, 5120u, 0u,
        0u, 0u, 1024u, 2446677u, 4060488u, 595200u, 38400u, 0u);
    return t[i];
}

@fragment fn fs_main(v: V) -> @location(0) vec4f {
    let k = v.kind;
    if (k < 49.9 || k >= 59.99) { discard; }
    let speck = hash(floor(v.pos.xy / 3.0));
    let rel = k - 50.0;
    let base = floor(rel + 0.001);
    let sp = u32(floor(base / 2.0 + 0.01));
    let right = base - f32(sp) * 2.0 > 0.5;
    let f10 = u32(floor((rel - base) * 10.0 + 0.5));
    let wet = f10 >= 4u;
    let fi = (f10 % 4u) / 2u;
    let young = f10 % 2u == 1u;
    let sc = select(7.0, 10.0, young);                      // a youngster is drawn smaller
    var ws = array<i32, 4>(12, 10, 14, 12);
    var hs = array<i32, 4>(8, 6, 8, 7);
    let w = ws[sp];
    let h = hs[sp];
    let bx = i32(floor(v.uv.x * sc));
    let by = i32(floor(-v.uv.y * sc));
    var top = select(3, 5, young) - h + 1;                  // walkers stand on their feet
    if (sp == 1u || sp == 3u) { top = -h / 2; }             // swimmers and fliers are centred
    let row = by - top;
    var col = bx + w / 2;
    if (!right) { col = w - 1 - col; }
    if (row < 0 || row >= h || col < 0 || col >= w) { discard; }
    let bits = (critter(sp * 16u + fi * 8u + u32(row)) >> (u32(col) * 2u)) & 3u;
    if (bits == 0u) { discard; }
    var body = array<vec3f, 4>(vec3f(0.62, 0.50, 0.40), vec3f(0.98, 0.52, 0.14), vec3f(0.90, 0.42, 0.12), vec3f(0.46, 0.32, 0.21));
    var dk = array<vec3f, 4>(vec3f(0.16, 0.12, 0.10), vec3f(0.08, 0.08, 0.14), vec3f(0.16, 0.09, 0.07), vec3f(0.14, 0.11, 0.09));
    var lt = array<vec3f, 4>(vec3f(0.96, 0.94, 0.91), vec3f(1.0, 0.86, 0.45), vec3f(0.98, 0.96, 0.91), vec3f(0.92, 0.88, 0.78));
    var c = body[sp];
    if (bits == 2u) { c = dk[sp]; }
    if (bits == 3u) { c = lt[sp]; }
    if (bits == 1u) { c *= 0.88 + 0.24 * (1.0 - f32(row) / f32(h)) + 0.06 * speck; }   // lit from above
    var a = 1.0;
    if (wet) {                                              // seen through the water
        c = mix(c, vec3f(0.20, 0.45, 0.75), 0.3);
        a = 0.85;
    }
    return vec4f(c, a);
}
