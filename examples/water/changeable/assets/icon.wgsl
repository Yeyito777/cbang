// The mute button: the icon texture, drawn with crisp pixels.

@group(0) @binding(0) var tex: texture_2d<f32>;
@group(0) @binding(1) var samp: sampler;

struct V {
    @builtin(position) pos: vec4f,
    @location(0) uv: vec2f,
    @location(1) bright: f32,
};

@vertex fn vs_main(@location(0) p: vec2f, @location(1) uv: vec2f, @location(2) b: f32) -> V {
    var o: V;
    o.pos = vec4f(p, 0.0, 1.0);
    o.uv = uv;
    o.bright = b;
    return o;
}

@fragment fn fs_main(v: V) -> @location(0) vec4f {
    let c = textureSample(tex, samp, v.uv);
    return vec4f(c.rgb * (0.6 + 0.4 * v.bright), c.a * (0.5 + 0.5 * v.bright));
}
