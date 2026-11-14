// Moves every star one step. Runs on the GPU, once per tick, for all of them.
struct U { time: f32, dt: f32, aspect: f32, cam: f32, pull: vec4f, reset: f32, p1: f32, p2: f32, p3: f32 };
struct Star { pos: vec3f, size: f32, vel: vec3f, heat: f32 };
@group(0) @binding(0) var<uniform> u: U;
@group(0) @binding(1) var<storage, read_write> stars: array<Star>;

fn hash(n: u32) -> f32 {
    var x = n * 747796405u + 2891336453u;
    x = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
    x = (x >> 22u) ^ x;
    return f32(x) / 4294967295.0;
}

@compute @workgroup_size(64) fn cs_main(@builtin(global_invocation_id) id: vec3u) {
    let i = id.x;
    if (i >= arrayLength(&stars)) { return; }
    var s = stars[i];
    if (u.reset > 0.5) {
        // a flat disc, each star on a circular orbit
        let a = hash(i * 3u) * 6.2831853;
        let r = 0.3 + 1.7 * sqrt(hash(i * 3u + 1u));
        let h = (hash(i * 3u + 2u) - 0.5) * 0.25 * (2.2 - r);
        s.pos = vec3f(cos(a) * r, h, sin(a) * r);
        s.vel = vec3f(-sin(a), 0.0, cos(a)) * (0.9 / sqrt(r));
        s.size = 0.004 + 0.006 * hash(i * 7u + 5u);
        s.heat = 0.0;
    } else {
        let toCentre = -s.pos;
        let d2 = dot(toCentre, toCentre) + 0.02;
        var acc = toCentre / (d2 * sqrt(d2)) * 0.8;
        let toPull = u.pull.xyz - s.pos;
        let p2 = dot(toPull, toPull) + 0.05;
        acc += toPull / (p2 * sqrt(p2)) * u.pull.w;
        s.vel += acc * u.dt;
        s.pos += s.vel * u.dt;
        s.heat = clamp(length(s.vel) * 0.55, 0.0, 1.0);
    }
    stars[i] = s;
}
