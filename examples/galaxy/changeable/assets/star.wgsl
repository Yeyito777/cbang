// One small glowing square per star: six corners, drawn once for every star.
struct U { time: f32, dt: f32, aspect: f32, cam: f32, pull: vec4f, reset: f32, p1: f32, p2: f32, p3: f32 };
@group(0) @binding(0) var<uniform> u: U;
struct V { @builtin(position) pos: vec4f, @location(0) uv: vec2f, @location(1) heat: f32 };

// the camera circles the centre, looking slightly down
fn view(p: vec3f) -> vec3f {
    let c = cos(u.cam); let s = sin(u.cam);
    var q = vec3f(p.x * c - p.z * s, p.y, p.x * s + p.z * c);
    let ct = cos(0.5); let st = -sin(0.5);
    q = vec3f(q.x, q.y * ct - q.z * st, q.y * st + q.z * ct);
    q.z += 3.4;
    return q;
}
fn project(v: vec3f) -> vec4f {
    let f = 1.6; let near = 0.1; let far = 20.0;
    return vec4f(v.x * f / u.aspect, v.y * f, (v.z - near) * far / (far - near), v.z);
}

@vertex fn vs_main(@location(0) corner: vec2f, @location(1) ps: vec4f, @location(2) vh: vec4f) -> V {
    var o: V;
    o.pos = project(view(ps.xyz) + vec3f(corner * ps.w, 0.0));
    o.uv = corner;
    o.heat = vh.w;
    return o;
}
@fragment fn fs_main(v: V) -> @location(0) vec4f {
    let d = dot(v.uv, v.uv);
    if (d > 1.0) { discard; }
    let glow = (1.0 - d) * (1.0 - d);
    let cold = vec3f(0.35, 0.5, 1.0);
    let hot = vec3f(1.0, 0.8, 0.45);
    return vec4f(mix(cold, hot, v.heat), glow * 0.6);
}
