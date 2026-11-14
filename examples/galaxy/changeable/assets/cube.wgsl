// Solid cubes. They write depth, so the stars behind them are hidden.
struct U { time: f32, dt: f32, aspect: f32, cam: f32, pull: vec4f, reset: f32, p1: f32, p2: f32, p3: f32 };
@group(0) @binding(0) var<uniform> u: U;
struct V { @builtin(position) pos: vec4f, @location(0) world: vec3f, @location(1) col: vec3f };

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

@vertex fn vs_main(@location(0) p: vec3f, @location(1) ps: vec4f, @location(2) cs: vec4f) -> V {
    let a = u.time * cs.w;
    let c = cos(a); let s = sin(a);
    let turned = vec3f(p.x * c - p.z * s, p.y, p.x * s + p.z * c);
    var o: V;
    o.world = ps.xyz + turned * ps.w;
    o.col = cs.rgb;
    o.pos = project(view(o.world));
    return o;
}
@fragment fn fs_main(v: V) -> @location(0) vec4f {
    let n = normalize(cross(dpdx(v.world), dpdy(v.world)));
    let light = 0.25 + 0.75 * abs(dot(n, normalize(vec3f(0.4, 0.8, -0.45))));
    return vec4f(v.col * light, 1.0);
}
