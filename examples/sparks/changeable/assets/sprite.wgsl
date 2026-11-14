// Sparks: coloured quads, added onto the background.

struct V { @builtin(position) pos: vec4f, @location(0) col: vec4f };

@vertex fn vs_main(@location(0) p: vec2f, @location(1) c: vec4f) -> V {
    var o: V;
    o.pos = vec4f(p, 0.0, 1.0);
    o.col = c;
    return o;
}

@fragment fn fs_main(v: V) -> @location(0) vec4f {
    return v.col;
}
