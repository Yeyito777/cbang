// Dirt and packed earth, drawn straight onto the screen: each grain a chunky disc whose
// shade is speckled in 3-pixel blocks, so a pile reads as pixelated soil.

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
    o.uv = corners[i % 6u];
    o.kind = s;
    o.id = i / 6u;
    return o;
}

fn hash(v: vec2f) -> f32 {
    return fract(sin(dot(v, vec2f(12.9898, 78.233))) * 43758.5453);
}

@fragment fn fs_main(v: V) -> @location(0) vec4f {
    if (v.kind < 5.0) { discard; }
    let cell = floor(v.pos.xy / 3.0);
    let q = floor(v.uv * 4.0) / 4.0;                // blocky disc edge
    if (dot(q, q) > 0.42 && (v.kind < 15.9 || (v.kind >= 21.5 && v.kind < 27.9))) { discard; }   // plants and effects draw their own shapes
    let grain = hash(vec2f(f32(v.id % 997u), 3.0));
    let speck = hash(cell);
    // soil colour follows its nitrogen: pale and sandy when spent, dark humus when rich
    let rich = clamp(fract(v.kind + 0.0001) / 0.45, 0.0, 1.0);
    let poor = mix(vec3f(0.50, 0.40, 0.26), vec3f(0.60, 0.49, 0.32), grain);
    let fair = mix(vec3f(0.30, 0.19, 0.10), vec3f(0.45, 0.30, 0.16), grain);
    let humus = mix(vec3f(0.16, 0.10, 0.06), vec3f(0.24, 0.15, 0.08), grain);
    var c = select(mix(fair, humus, (rich - 0.4) / 0.6), mix(poor, fair, rich / 0.4), rich < 0.4);
    c *= 0.8 + 0.35 * speck;
    if (speck > 0.93) { c = vec3f(0.55, 0.47, 0.36); }    // the odd pebble
    var a = 1.0;
    let k = v.kind;
    if (k >= 44.9) {                                        // blast effects
        let f = fract(k);
        let p = floor(v.uv * 12.0) / 12.0;                  // chunky pixels
        if (k < 45.95) {                                    // a meteor's tail: white at the head, fading to red
            let t = (p.y + 1.0) * 0.5;                      // 1 at the head .. 0 at the far end
            let wide = 0.12 + 0.88 * pow(t, 0.8);
            let ax = abs(p.x) / wide;
            if (ax > 1.0 || speck > 0.25 + 1.1 * t || t < 0.02) { discard; }
            c = vec3f(0.85, 0.18, 0.06);
            if (ax < 0.7) { c = vec3f(1.0, 0.50, 0.10); }
            if (ax < 0.4 && t > 0.3) { c = vec3f(1.0, 0.82, 0.30); }
            if (ax < 0.2 && t > 0.6) { c = vec3f(1.0, 0.97, 0.85); }
            if (speck > 0.9 - 0.2 * f) { c *= 1.15; }
            a = clamp(0.25 + 0.85 * t, 0.0, 1.0) * select(0.55, 1.0, ax < 0.7);
        } else if (k < 46.95) {                             // the flash
            c = vec3f(1.0, 0.92, 0.75);
            a = f * 0.55;
        } else if (k >= 47.95) {                            // the brush ring round the pointer (red when erasing)
            let r = length(v.uv);
            if (abs(r - 0.96) > 0.03) { discard; }
            let red = f >= 0.5;
            c = select(vec3f(0.95, 0.97, 1.0), vec3f(1.0, 0.45, 0.40), red);
            a = 0.55 * select(f, f - 0.5, red) / 0.45;
        } else {                                            // the shock wave: a bright ring
            let r = length(p);
            let edge = abs(r - 0.9);
            if (edge > 0.09 || r > 1.0) { discard; }
            c = select(vec3f(1.0, 0.70, 0.35), vec3f(1.0, 0.95, 0.85), edge < 0.035);
            a = f * select(0.5, 0.9, edge < 0.035);
        }
    } else if (k >= 34.5) {                                 // trees: wood (35..39) and leaves (40..44)
        let leaf = k >= 39.9;
        let base = select(35.0, 40.0, leaf);
        let sp = floor(k - base + 0.02);                    // 0 oak 1 pine 2 birch 3 willow 4 cherry
        let fr = k - base - sp;
        if (!leaf) {
            let branch = fr > 0.25;
            var w = select(0.5, 0.3, branch);
            if (sp == 2.0) { w *= 0.8; }
            if (abs(q.x) > w) { discard; }
            let groove = u32(cell.x) % 2u == 0u;
            c = mix(vec3f(0.29, 0.19, 0.10), vec3f(0.40, 0.27, 0.15), speck);               // oak
            if (sp == 1.0) { c = mix(vec3f(0.36, 0.19, 0.11), vec3f(0.48, 0.27, 0.15), speck); }   // pine: red-brown
            if (sp == 3.0) { c = mix(vec3f(0.32, 0.28, 0.21), vec3f(0.43, 0.38, 0.29), speck); }   // willow: grey-brown
            if (sp == 4.0) { c = mix(vec3f(0.33, 0.15, 0.12), vec3f(0.44, 0.21, 0.17), speck); }   // cherry: dark red
            if (groove) { c *= 0.8; }
            if (sp == 4.0 && u32(cell.y) % 3u == 0u) { c *= 1.25; }                           // cherry's bands
            if (sp == 2.0) {                                // birch: white, with black marks
                c = mix(vec3f(0.84, 0.83, 0.79), vec3f(0.93, 0.92, 0.88), speck);
                if (hash(vec2f(cell.x, floor(cell.y / 2.0))) > 0.78) { c = vec3f(0.14, 0.13, 0.13); }
            }
        } else {
            let ph = clamp(fr / 0.95, 0.0, 1.0);
            var autumn = smoothstep(0.5, 0.66, ph) * (1.0 - smoothstep(0.9, 1.0, ph));
            var bare = select(smoothstep(0.78, 0.88, ph), 1.0 - smoothstep(0.0, 0.08, ph), ph < 0.1);
            let winter = select(smoothstep(0.76, 0.84, ph), 1.0 - smoothstep(0.0, 0.05, ph), ph < 0.1);
            let d2 = dot(q, q);
            let shade = 0.78 + 0.22 * (q.y + 1.0) * 0.5 + select(0.0, 0.1, q.x < 0.0 && q.y > 0.25);   // lit from the top left
            if (sp == 1.0) {                                // pine: dark needles, evergreen
                autumn = 0.0;
                bare = 0.0;
                if (d2 > 0.85 || speck < 0.12) { discard; }
                c = mix(vec3f(0.07, 0.25, 0.17), vec3f(0.13, 0.38, 0.23), speck) * shade;
                if (winter > 0.5 && q.y > 0.2) { c = vec3f(0.90, 0.94, 1.0); }               // snow on the tiers
            } else if (sp == 3.0) {                         // willow: hanging streaks
                if (d2 > 0.95 || (u32(cell.x) % 2u == 1u && q.y < 0.3) || speck < 0.85 * bare) { discard; }
                c = mix(vec3f(0.38, 0.60, 0.20), vec3f(0.52, 0.72, 0.30), speck) * shade;
                c = mix(c, vec3f(0.85, 0.75, 0.25), autumn);
            } else if (sp == 2.0) {                         // birch: small light leaves, gold in autumn
                if (d2 > 0.62 || speck < 0.2 || speck < 0.85 * bare) { discard; }
                c = mix(vec3f(0.38, 0.62, 0.20), vec3f(0.54, 0.77, 0.30), speck) * shade;
                c = mix(c, vec3f(0.96, 0.80, 0.20) * (0.85 + 0.2 * speck), autumn);
            } else if (sp == 4.0) {                         // cherry: pink blossom in spring
                if (d2 > 0.85 || speck < 0.85 * bare) { discard; }
                c = mix(vec3f(0.18, 0.45, 0.17), vec3f(0.28, 0.58, 0.22), speck) * shade;
                let bloom = 1.0 - smoothstep(0.12, 0.22, ph);
                c = mix(c, select(vec3f(0.97, 0.70, 0.80), vec3f(1.0, 0.90, 0.94), speck > 0.7), bloom);
                c = mix(c, vec3f(0.82, 0.28, 0.17), autumn);
            } else {                                        // oak: lumpy, dense, russet in autumn
                if (d2 > 0.95 || speck < 0.1 || speck < 0.85 * bare) { discard; }
                c = mix(vec3f(0.12, 0.36, 0.12), vec3f(0.24, 0.52, 0.17), speck) * shade;
                var fall = vec3f(0.66, 0.36, 0.12);
                if (grain > 0.6) { fall = vec3f(0.80, 0.52, 0.14); }
                c = mix(c, fall * (0.85 + 0.2 * speck), autumn);
            }
            c = mix(c, vec3f(0.38, 0.27, 0.15), bare * 0.8);
        }
    } else if (k >= 30.9) {                                 // a meteor: cracked rock in white-hot plasma, in a glow
        let p = floor(v.uv * 10.0) / 10.0;
        let r = length(p) + 0.12 * (hash(floor(p * 5.0) + vec2f(7.0, 1.0)) - 0.5);   // a lumpy outline
        if (r > 1.0) { discard; }
        if (r < 0.42) {
            c = mix(vec3f(0.22, 0.16, 0.13), vec3f(0.36, 0.27, 0.21), speck);
            if (hash(floor(p * 7.0)) > 0.8) { c = vec3f(1.0, 0.55, 0.12); }   // glowing cracks
        } else if (r < 0.58) {
            c = select(vec3f(1.0, 0.78, 0.35), vec3f(1.0, 0.98, 0.9), speck > 0.4);
        } else {
            c = select(vec3f(0.95, 0.35, 0.08), vec3f(1.0, 0.6, 0.15), speck > 0.5);
            a = (1.0 - r) / 0.42 * (0.6 + 0.4 * fract(k));
            if (speck > 0.75 + 0.25 * (1.0 - r)) { discard; }
        }
    } else if (k >= 29.5) {                                 // the laser beam: a white-hot core in red
        let ax = abs(q.x);
        if (ax > 0.75) { discard; }
        let flick = fract(k);
        c = select(select(vec3f(0.75, 0.08, 0.08), vec3f(1.0, 0.25, 0.20), ax < 0.5), vec3f(1.0, 0.92, 0.92), ax < 0.25);
        a = select(0.45 + 0.2 * flick, 1.0, ax < 0.5);
    } else if (k >= 15.9) {                                 // living things, and their remains
        let kk = floor(k + 0.02);
        let ph = clamp((k - kk) / 0.95, 0.0, 1.0);          // the season
        let autumn = smoothstep(0.5, 0.66, ph) * (1.0 - smoothstep(0.9, 1.0, ph));
        let bare = select(smoothstep(0.78, 0.88, ph), 1.0 - smoothstep(0.0, 0.08, ph), ph < 0.1);
        if (kk < 16.5) {
            // grass grows out of the soil under it: a turf of roots and green that
            // fades down into the dirt, and blades whose height follows the screen
            // column, so neighbouring patches join into one lawn
            if (abs(v.uv.x) > 0.8) { discard; }
            let y = floor(v.uv.y / 0.15) * 0.15;            // 3-pixel steps, as the rest
            let ground = 0.05 + 0.1 * grain;                // the soil's top, in this quad
            let column = hash(vec2f(cell.x, 11.0));
            if (y < ground) {
                let up = (y - (ground - 0.6)) / 0.6;        // 0 deep .. 1 at the top
                if (up < 0.0 || speck > up * 1.1) { discard; }
                c = mix(vec3f(0.13, 0.36, 0.11), vec3f(0.24, 0.52, 0.16), speck);
            } else {
                let tall = 0.1 + 0.5 * column * column;
                if (column < 0.25 || y > ground + tall) { discard; }
                let tip = (y - ground) / tall;
                c = mix(vec3f(0.20, 0.52, 0.16), vec3f(0.46, 0.78, 0.28), tip * 0.8 + 0.2 * speck);
            }
            c = mix(c, vec3f(0.56, 0.50, 0.24), 0.7 * bare + 0.3 * autumn);
        } else if (kk < 17.5) {                             // moss: a low damp carpet
            if (q.y > -0.25 || dot(q, q) > 1.0) { discard; }
            c = mix(vec3f(0.17, 0.34, 0.12), vec3f(0.33, 0.52, 0.18), speck);
        } else if (kk < 18.5) {                             // shrub: a round bush, berries in summer
            if (dot(q, q) > 0.8 || speck < 0.5 * bare) { discard; }
            c = mix(vec3f(0.12, 0.34, 0.12), vec3f(0.24, 0.50, 0.18), speck);
            c = mix(c, vec3f(0.52, 0.34, 0.12), autumn * 0.8);
            if (speck > 0.93 && ph > 0.3 && ph < 0.6) { c = vec3f(0.78, 0.12, 0.16); }
        } else if (kk < 19.5) {                             // wood: bark
            if (abs(q.x) > 0.5) { discard; }
            c = mix(vec3f(0.29, 0.18, 0.09), vec3f(0.40, 0.26, 0.14), grain) * (0.85 + 0.25 * speck);
            if (u32(cell.x) % 2u == 0u) { c *= 0.82; }
        } else if (kk < 20.5) {                             // leaves: green, then autumn, then bare
            if (dot(q, q) > 0.95 || speck < 0.85 * bare) { discard; }
            var fall = vec3f(0.90, 0.72, 0.16);
            if (grain < 0.66) { fall = vec3f(0.80, 0.18, 0.10); }
            if (grain < 0.33) { fall = vec3f(0.88, 0.40, 0.08); }
            c = mix(vec3f(0.15, 0.42, 0.14), vec3f(0.30, 0.62, 0.20), speck);
            c = mix(c, fall * (0.85 + 0.25 * speck), autumn);
            c = mix(c, vec3f(0.38, 0.27, 0.15), bare * 0.8);
        } else if (kk < 21.5) {                             // algae: green flecks in the water
            if (dot(q, q) > 0.3 || speck < 0.3) { discard; }
            c = vec3f(0.24, 0.60, 0.22) * (0.8 + 0.4 * speck);
            a = 0.9;
        } else if (kk < 22.5) {                             // litter: dead leaves
            c = mix(vec3f(0.30, 0.17, 0.07), vec3f(0.50, 0.30, 0.10), speck);
            if (speck > 0.9) { c = vec3f(0.66, 0.38, 0.10); }
        } else if (kk < 23.5) {                             // ash
            c = mix(vec3f(0.34, 0.33, 0.33), vec3f(0.58, 0.57, 0.55), speck);
        } else if (kk < 24.5) {                             // rubble: broken grey rock
            c = mix(vec3f(0.30, 0.29, 0.32), vec3f(0.50, 0.48, 0.52), grain) * (0.8 + 0.35 * speck);
            if (speck > 0.9) { c = vec3f(0.62, 0.60, 0.64); }
        } else if (kk < 25.5) {                             // sandstone: tan, in strata
            let band = hash(vec2f(floor(cell.y / 2.0), 3.0));
            c = mix(vec3f(0.64, 0.50, 0.31), vec3f(0.78, 0.63, 0.41), band) * (0.88 + 0.2 * speck);
        } else if (kk < 26.5) {                             // shale: dark, in thin layers
            let band = hash(vec2f(cell.y, 5.0));
            c = mix(vec3f(0.22, 0.23, 0.27), vec3f(0.33, 0.34, 0.39), band) * (0.9 + 0.15 * speck);
        } else if (kk < 27.5) {                             // stone: speckled grey granite
            c = mix(vec3f(0.42, 0.42, 0.46), vec3f(0.55, 0.55, 0.59), grain) * (0.82 + 0.3 * speck);
            if (speck < 0.08) { c = vec3f(0.18, 0.18, 0.21); }
            if (speck > 0.93) { c = vec3f(0.76, 0.73, 0.70); }
        } else {                                            // a spark: white-hot, cooling to red
            let life = (k - 28.0) / 0.9;
            if (dot(q, q) > 0.13) { discard; }
            c = vec3f(0.85, 0.20, 0.05);
            if (life > 0.3) { c = vec3f(1.0, 0.55, 0.12); }
            if (life > 0.6) { c = vec3f(1.0, 0.88, 0.45); }
            if (life > 0.85) { c = vec3f(1.0, 1.0, 0.92); }
        }
    } else if (k >= 6.5 && k < 7.5) {                       // packed earth: darker, banded
        c = c * 0.75;
        if (u32(cell.y) % 5u == 0u && speck > 0.4) { c *= 1.25; }
    } else if (k < 8.5 && k >= 7.5) {                       // mud: dark and wet, with shiny specks
        c = c * 0.62;
        if (speck > 0.9) { c = vec3f(0.45, 0.38, 0.30); }
    } else if (k < 9.5 && k >= 8.5) {                       // brick: red-orange, mortar lines
        c = mix(vec3f(0.52, 0.20, 0.12), vec3f(0.62, 0.27, 0.15), grain) * (0.85 + 0.2 * speck);
        if (u32(cell.y) % 3u == 0u) { c = vec3f(0.36, 0.30, 0.27); }
    } else if (k < 10.5 && k >= 9.5) {                      // plant stem with leaves
        if (abs(q.x) > 0.26 && !(q.y > 0.0 && q.y < 0.5 && (q.x > 0.0) == (v.id % 2u == 0u))) { discard; }
        c = mix(vec3f(0.16, 0.48, 0.16), vec3f(0.30, 0.66, 0.20), speck);
    } else if (k < 12.0 && k >= 10.5) {                     // flower: petals round a yellow middle
        let f = k - 11.0;
        var petal = vec3f(0.95, 0.42, 0.62);
        if (f > 0.15) { petal = vec3f(0.98, 0.92, 0.95); }
        if (f > 0.45) { petal = vec3f(0.55, 0.50, 0.98); }
        c = select(petal, vec3f(1.0, 0.85, 0.25), dot(q, q) < 0.07);
        if (speck > 0.85) { c *= 0.85; }
    } else if (k < 13.0 && k >= 12.0) {                     // ember: flickering fire
        let h = k - 12.0;
        c = mix(vec3f(0.85, 0.20, 0.04), vec3f(1.0, 0.85, 0.30), h * speck);
        if (speck > 0.7) { c = vec3f(1.0, 0.95, 0.6); }
    } else if (k >= 15.0) {                                 // seed: a small pale oval
        if (dot(q * vec2f(1.3, 1.0), q * vec2f(1.3, 1.0)) > 0.2) { discard; }
        c = select(vec3f(0.78, 0.62, 0.38), vec3f(0.92, 0.82, 0.58), q.x < 0.0 && q.y > 0.0);
    } else if (k >= 13.0) {                                 // steam (13..14) or smoke (14..15)
        let smoke = k >= 14.0;
        let life = select(k - 13.0, k - 14.0, smoke) / 0.9;
        if (speck > 0.25 + 0.6 * life) { discard; }
        c = select(vec3f(0.85, 0.90, 0.95), vec3f(0.35, 0.33, 0.36), smoke);
        a = 0.35 + 0.4 * life;
    }
    return vec4f(c, a);
}
