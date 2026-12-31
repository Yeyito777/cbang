use super::*;
use std::ffi::CStr;

// Exercise the C boundary, including ownership, rather than invoking the
// individual Naga passes in isolation.
fn compile(text: &str, target: c_int, stage: c_int) -> Result<(CbShader, Vec<u8>)> {
    unsafe {
        let mut out = std::mem::MaybeUninit::uninit();
        let mut error = [0; 512];
        let ok = cb_shader_translate(
            text.as_ptr(),
            text.len(),
            target,
            stage,
            out.as_mut_ptr(),
            error.as_mut_ptr(),
            error.len(),
        );
        let mut shader = out.assume_init();
        if ok == 0 {
            assert!(shader.data.is_null());
            return Err(CStr::from_ptr(error.as_ptr()).to_str().unwrap().to_owned());
        }
        assert_eq!(error[0], 0);
        assert_eq!(shader.data.align_offset(4), 0);
        let code = slice::from_raw_parts(shader.data.cast::<u8>(), shader.bytes).to_vec();
        if target == MSL {
            assert_eq!(*shader.data.cast::<u8>().add(shader.bytes), 0);
        }
        cb_shader_free(&mut shader);
        cb_shader_free(&mut shader);
        Ok((shader, code))
    }
}

const COMPUTE_SHADER: &str = r#"
    struct D { tag: u32, values: array<u32> }
    @group(0) @binding(3) var<storage,read_write> dst: D;
    @group(0) @binding(1) var<storage,read> src: array<u32>;
    @group(0) @binding(0) var<uniform> offset: u32;
    @group(0) @binding(2) var unused: sampler;
    override threads: u32 = 8u;
    @compute @workgroup_size(threads,2,1) fn cs_main(@builtin(global_invocation_id) id: vec3u) {
        for (var i = id.x; i < arrayLength(&dst.values); i++) {
            dst.values[i] = src[i + offset];
        }
    }
"#;

#[test]
fn unsized_buffers() {
    let (s, code) = compile(COMPUTE_SHADER, MSL, COMPUTE).unwrap();
    assert_eq!(s.workgroup, [8, 2, 1]);
    assert_eq!((s.nbindings, s.nsizes), (3, 2));
    let [uni, src, dst, ..] = s.bindings;
    // Metal slots follow declaration order even after sorting by binding.
    assert_eq!((uni.slot, src.slot, dst.slot), (2, 1, 0));
    assert_eq!((uni.kind, uni.min_bytes, uni.size_index), (UNIFORM, 4, -1));
    assert_eq!(
        (src.binding, src.kind, src.min_bytes, src.size_index),
        (1, STORAGE, 4, 1)
    );
    assert_eq!(
        (dst.binding, dst.kind, dst.min_bytes, dst.size_index),
        (3, STORAGE_RW, 8, 0)
    );
    let text = str::from_utf8(&code).unwrap();
    assert!(text.contains("[[buffer(28)]]") && text.contains("_buffer_sizes."));
    assert!(text.contains("metal::min") && text.contains("loop_bound"));
    let (s, code) = compile(COMPUTE_SHADER, SPV, COMPUTE).unwrap();
    assert_eq!(s.nsizes, 0);
    let [uni, src, dst, ..] = s.bindings;
    assert_eq!((uni.slot, src.slot, dst.slot), (0, 1, 3));
    assert_eq!(
        (uni.size_index, src.size_index, dst.size_index),
        (-1, -1, -1)
    );
    assert_eq!(&code[..4], &0x07230203u32.to_ne_bytes());
}

const GRAPHICS: &str = r#"
    struct In { @location(0) pos: vec2f, @location(1) ix: u32 }
    struct V { @builtin(position) pos: vec4f, @location(2) uv: vec2f }
    struct O { @builtin(frag_depth) z: f32, @location(1) c: vec4f }
    @group(0) @binding(20) var image: texture_2d_array<f32>;
    @group(0) @binding(21) var samp: sampler;
    @vertex fn vs_main(v: In) -> V { return V(vec4f(v.pos,0,1),v.pos); }
    @fragment fn fs_main(@location(2) uv: vec2f) -> O {
        return O(0.5, textureSample(image,samp,uv,0));
    }
"#;

#[test]
fn consecutive_stages_reuse_only_the_same_text() {
    for target in [SPV, MSL] {
        // Get each stage from a fresh parse, then repeat in the order
        // used by gpu_shader followed by gpu_pipeline.
        LAST_SHADER.set(None);
        let (_, vertex) = compile(GRAPHICS, target, VERTEX).unwrap();
        LAST_SHADER.set(None);
        let (_, fragment) = compile(GRAPHICS, target, FRAGMENT).unwrap();
        let mut text = GRAPHICS.to_owned();
        unsafe {
            assert_eq!(
                cb_shader_validate(text.as_ptr(), text.len(), ptr::null_mut(), 0),
                1
            );
        }
        let (key, checked) = LAST_SHADER.take().unwrap();
        LAST_SHADER.set(Some((key, Rc::clone(&checked))));
        assert_eq!(compile(&text, target, VERTEX).unwrap().1, vertex);
        assert_eq!(Rc::strong_count(&checked), 2);
        assert_eq!(compile(&text, target, FRAGMENT).unwrap().1, fragment);
        assert!(LAST_SHADER.take().is_none());

        // Same address and length, different shader. An invalid edit
        // must still be diagnosed and a subsequent repair must work.
        compile(&text, target, VERTEX).unwrap();
        let at = text.find("struct").unwrap();
        text.replace_range(at..at + 1, "?");
        assert!(compile(&text, target, FRAGMENT).is_err());
        text.replace_range(at..at + 1, "s");
        assert_eq!(compile(&text, target, FRAGMENT).unwrap().1, fragment);
    }
}

#[test]
fn private_stage_slots() {
    let checked = validated(GRAPHICS, true).unwrap();
    std::thread::spawn(|| {
        assert!(LAST_SHADER.take().is_none());
        validated(COMPUTE_SHADER, true).unwrap();
        compile(COMPUTE_SHADER, SPV, COMPUTE).unwrap();
        assert!(LAST_SHADER.take().is_none());
    })
    .join()
    .unwrap();
    assert!(Rc::ptr_eq(&checked, &validated(GRAPHICS, false).unwrap()));
}

#[test]
fn entry_points() {
    for target in [MSL, SPV] {
        let (vs, code) = compile(GRAPHICS, target, VERTEX).unwrap();
        assert_eq!(&vs.inputs[..3], &[2, 11, 0]);
        assert_eq!(vs.nbindings, 0);
        let (_, points) = compile(GRAPHICS, target, POINT_VERTEX).unwrap();
        assert_ne!(code, points);
        if target == MSL {
            let vertex = str::from_utf8(&code).unwrap();
            assert!(vertex.contains("[[stage_in]]") && vertex.contains("[[attribute(1)]]"));
            assert!(!vertex.contains("[[point_size]]"));
            assert!(str::from_utf8(&points).unwrap().contains("[[point_size]]"));
        }
        let (fs, _) = compile(GRAPHICS, target, FRAGMENT).unwrap();
        assert_eq!((fs.outputs, fs.writes_depth, fs.nbindings), (2, 1, 2));
        let [tex, sampler, ..] = fs.bindings;
        assert_eq!(
            (tex.kind, tex.dimension, sampler.kind),
            (TEXTURE, 2, SAMPLER)
        );
        if target == MSL {
            assert_eq!((tex.slot, sampler.slot), (0, 0));
        } else {
            assert_eq!((tex.slot, sampler.slot), (20, 21));
        }
    }
}

#[test]
fn rejected_before_driver() {
    let mismatch = GRAPHICS.replace("fs_main(@location(2)", "fs_main(@location(1)");
    assert!(compile(&mismatch, SPV, FRAGMENT)
        .err()
        .unwrap()
        .contains("does not match"));
    assert!(compile(GRAPHICS, MSL, COMPUTE).is_err());
    for source in [
        "@compute @workgroup_size(257) fn cs_main() {}",
        "@compute @workgroup_size(16,17) fn cs_main() {}",
        "var<workgroup> mem: array<u32,4097>; @compute @workgroup_size(1) fn cs_main(){mem[1]=2u;}",
        "@group(1) @binding(0) var<uniform> u: u32; @compute @workgroup_size(1) fn cs_main(){let n = u;}",
    ] { assert!(compile(source,SPV,COMPUTE).is_err(),"{source}"); }
}

#[test]
fn workgroup_memory() {
    // Metal's kernel takes each used variable as an argument whose length we set, in the same order.
    let source = "var<workgroup> a: array<u32,5>; var<workgroup> unused: array<u32,9>; var<workgroup> b: atomic<u32>; @group(0) @binding(0) var<storage,read_write> o: array<u32>; @compute @workgroup_size(4) fn cs_main(@builtin(local_invocation_index) i: u32) { a[i] = i; atomicAdd(&b, i); workgroupBarrier(); o[i] = a[i] + atomicLoad(&b); }";
    let (shader, code) = compile(source, MSL, COMPUTE).unwrap();
    assert_eq!((shader.nshared, &shader.shared[..3]), (2, &[32, 16, 0][..]));
    let text = str::from_utf8(&code).unwrap();
    assert_eq!(text.matches(", threadgroup ").count(), 2, "{text}");
}

#[test]
fn bounded_diagnostics() {
    let mut msg = [42; 9];
    unsafe {
        assert_eq!(
            cb_shader_validate(b"broken".as_ptr(), 6, msg.as_mut_ptr(), 8),
            0
        );
        assert_ne!(msg[0], 0);
        assert_eq!(&msg[7..], &[0, 42]);
        assert_eq!(
            cb_shader_validate([255u8].as_ptr(), 1, ptr::null_mut(), 0),
            0
        );
        assert_eq!(cb_shader_validate(ptr::null(), 0, ptr::null_mut(), 0), 0);
    }
}

fn cuda(text: &str) -> Result<(CbShader, String)> {
    unsafe {
        let mut shader = std::mem::MaybeUninit::uninit();
        let mut err = [0; 512];
        let ok = cb_shader_ptx(
            text.as_ptr(),
            text.len(),
            shader.as_mut_ptr(),
            err.as_mut_ptr(),
            err.len(),
        );
        let mut shader = shader.assume_init();
        if ok == 0 {
            assert!(shader.data.is_null());
            return Err(CStr::from_ptr(err.as_ptr()).to_str().unwrap().to_owned());
        }
        let ptx = CStr::from_ptr(shader.data.cast())
            .to_str()
            .unwrap()
            .to_owned();
        assert_eq!(shader.bytes, ptx.len());
        cb_shader_free(&mut shader);
        Ok((shader, ptx))
    }
}

const CUDA: &str = r#"
    // PTX must never contain this comment or the names of my variables.
    @group(0) @binding(7) var<storage,read_write> secret_output: array<f32>;
    @group(0) @binding(0) var<storage,read> input: array<f32>;
    @group(0) @binding(2) var<storage,read_write> other: array<u32>;
    @compute @workgroup_size(256) fn cs_main(@builtin(global_invocation_id) id: vec3u) {
        let i = id.x;
        let p = vec2f(input[i],input[i + 1u]);
        if (i < arrayLength(&input)) {
            secret_output[i] = mix(dot(p,p),p.y,0.25);
            other[i] = select(i,0u,p.x < 0.0);
        }
    }
"#;

#[test]
fn cuda_dispatch_and_bounds() {
    let (s, ptx) = cuda(CUDA).unwrap();
    assert_eq!(s.workgroup, [256, 1, 1]);
    assert_eq!(s.nbindings, 3);
    let [a, b, c, ..] = s.bindings;
    assert_eq!((a.binding, b.binding, c.binding), (0, 2, 7));
    assert_eq!((a.kind, b.kind, c.kind), (STORAGE, STORAGE_RW, STORAGE_RW));
    assert!(!ptx.contains("secret_output") && !ptx.contains("this comment"));
    assert_eq!(ptx.matches(".param .u64 B").count(), 8);
    assert!(ptx.contains(".param .u32 N") && ptx.contains(".reqntid 256, 1, 1"));
    assert!(ptx.contains("setp.ge.u32 %p, %r0, %r2;\n    @%p ret;"));
    assert_eq!(ptx.matches("setp.lt.u32 %p,").count(), 5);
    assert_eq!(ptx.matches("@%p mul.wide.u32 %addr,").count(), 4);
    assert_eq!(ptx.matches("@%p ld.global.b32").count(), 2);
    assert_eq!(ptx.matches("@%p st.global.b32").count(), 2);
    for l in ptx.lines().filter(|line| line.contains(".global.")) {
        assert!(l.trim().starts_with("@%p ") && l.contains("[%addr]"));
    }
}

#[test]
fn cuda_rejects_unbounded_or_unsupported_work() {
    for invalid in [
        CUDA.replace("256", "64"),
        CUDA.replace("binding(7)", "binding(8)"),
        CUDA.replace("group(0)", "group(1)"),
        CUDA.replace(
            "let i = id.x;",
            "loop { if (id.x == 0u) {break;} } let i = id.x;",
        ),
        CUDA.replace(
            "let i = id.x;",
            &format!("var t = id.x; {} let i = t;", "t += 1u;".repeat(300)),
        ),
        CUDA.replace("let i = id.x;", "workgroupBarrier(); let i = id.x;"),
        CUDA.replace("array<f32>", "array<f32,100>"),
        CUDA.split("if (i").next().unwrap().to_owned() + "}",
    ] {
        assert!(cuda(&invalid).is_err());
    }
}

#[test]
fn strips() {
    let text = r#"
        struct In { @location(0) a: u32, @location(1) p: vec3f, @builtin(vertex_index) v: u32, @location(2) k: i32 }
        struct Out { @builtin(position) at: vec4f, @location(0) @interpolate(flat) id: u32 }
        @group(0) @binding(0) var<storage,read> table: array<vec4f>;
        @vertex fn vs_main(in: In, @builtin(instance_index) n: u32) -> Out {
            return Out(table[in.a + n] + vec4f(in.p, f32(in.v + u32(in.k))), n);
        }
        @fragment fn fs_main(in: Out) -> @location(0) vec4f { return vec4f(f32(in.id)); }
    "#;
    let (s, code) = compile(text, MSL, STRIP_VERTEX).unwrap();
    let code = String::from_utf8(code).unwrap();
    assert_eq!((s.nbindings, s.nsizes), (1, 1));
    assert_eq!(s.inputs[..4], [11, 3, 12, 0]);
    assert!(!code.contains("[[stage_in]]") && !code.contains("[[instance_id]]"));
    assert!(code.contains("[[vertex_id]]") && code.contains("[[buffer(30)]]"));
    assert!(code.contains("constant uint& strip_first [[buffer(29)]]"));
    assert!(!code.contains("inner[67108864]") && code.contains("inner[1]"));
    // no attributes: only the numbers change
    let plain = "@vertex fn vs_main(@builtin(vertex_index) v: u32, @builtin(instance_index) n: u32) -> @builtin(position) vec4f { return vec4f(f32(v), f32(n), 0.0, 1.0); }";
    let (_, code) = compile(plain, MSL, STRIP_VERTEX).unwrap();
    let code = String::from_utf8(code).unwrap();
    assert!(!code.contains("[[buffer(30)]]") && !code.contains("[[instance_id]]"));
    // a picture over the whole screen has nothing to gain
    let screen = "@vertex fn vs_main(@builtin(vertex_index) v: u32) -> @builtin(position) vec4f { return vec4f(f32(v)); }";
    assert!(compile(screen, MSL, STRIP_VERTEX).is_err());
}

#[test]
fn unsigned_texture_loads() {
    use spirv::Op;
    use std::collections::HashMap;

    for (ty, args) in [
        ("texture_2d<f32>", "id.xy, 0"),
        ("texture_depth_2d", "id.xy, 0"),
        ("texture_2d_array<f32>", "id.xy, 1u, 0"),
        ("texture_3d<f32>", "id, 0"),
        ("texture_2d<f32>", "vec2i(id.xy), 0"),
    ] {
        let shader = format!(
            "@group(0) @binding(0) var tex: {ty};
             @group(0) @binding(1) var<storage, read_write> dst: array<f32>;
             @compute @workgroup_size(1) fn cs_main(@builtin(global_invocation_id) id: vec3u) {{
                 dst[0] = vec4f(textureLoad(tex, {args})).x;
             }}"
        );
        let (_, code) = compile(&shader, SPV, COMPUTE).unwrap();
        let words: Vec<_> = code
            .chunks_exact(4)
            .map(|w| u32::from_ne_bytes(w.try_into().unwrap()))
            .collect();
        let mut vector = HashMap::new();
        let mut scalar = HashMap::new();
        let mut checked = 0;
        let mut at = 5;
        while at < words.len() {
            let end = at + (words[at] >> 16) as usize;
            let w = &words[at..end];
            match Op::from_u32(w[0] & 0xffff) {
                Some(Op::TypeVector) => {
                    vector.insert(w[1], w[2]);
                }
                Some(Op::Constant) => {
                    scalar.insert(w[2], w[1]);
                }
                Some(Op::ConstantComposite) if vector.contains_key(&w[1]) => {
                    for component in &w[3..] {
                        assert_eq!(scalar[component], vector[&w[1]], "{ty} {args}");
                    }
                    checked += 1;
                }
                Some(Op::Function) => break,
                _ => {}
            }
            at = end;
        }
        assert!(checked > 0);
    }
}

#[test]
fn workgroup_memory_has_no_layout() {
    use spirv::Op;

    // The type of each variable a decoration reaches, by the variable's storage class.
    let laid_out = |shader: &str| {
        let (_, code) = compile(shader, SPV, COMPUTE).unwrap();
        let words: Vec<_> = code
            .chunks_exact(4)
            .map(|w| u32::from_ne_bytes(w.try_into().unwrap()))
            .collect();
        let mut decorated = Vec::new();
        let mut parts = std::collections::HashMap::new();
        let mut found = Vec::new();
        let mut at = 5;
        while at < words.len() {
            let end = at + (words[at] >> 16) as usize;
            let w = &words[at..end];
            match Op::from_u32(w[0] & 0xffff) {
                Some(Op::Decorate) if w[2] == spirv::Decoration::ArrayStride as u32 => decorated.push(w[1]),
                Some(Op::MemberDecorate) if w[3] == spirv::Decoration::Offset as u32 => decorated.push(w[1]),
                Some(Op::TypeArray | Op::TypeRuntimeArray) => {
                    parts.insert(w[1], vec![w[2]]);
                }
                Some(Op::TypeStruct) => {
                    parts.insert(w[1], w[2..].to_vec());
                }
                Some(Op::TypePointer) => {
                    parts.insert(w[1], vec![w[3]]);
                }
                Some(Op::Variable) => {
                    let mut next = vec![w[1]];
                    while let Some(id) = next.pop() {
                        if decorated.contains(&id) {
                            found.push(w[3]);
                        }
                        next.extend(parts.get(&id).into_iter().flatten());
                    }
                }
                Some(Op::Function) => break,
                _ => {}
            }
            at = end;
        }
        found
    };
    let buffer = spirv::StorageClass::StorageBuffer as u32;
    let own = laid_out(
        "struct Line { a: vec4u, b: mat2x2f, c: array<f32, 3> }
         var<workgroup> lines: array<Line, 8>;
         @group(0) @binding(0) var<storage, read_write> dst: array<vec2f>;
         @compute @workgroup_size(8) fn cs_main(@builtin(local_invocation_index) i: u32) {
             lines[i].b[0].x = f32(i);
             workgroupBarrier();
             dst[i] = lines[7u - i].b[0];
         }",
    );
    // The runtime array and the struct round it.
    assert_eq!(own, [buffer; 2]);
    // One type for both: the buffer needs the stride.
    let shared = laid_out(
        "var<workgroup> line: array<u32, 8>;
         @group(0) @binding(0) var<storage, read_write> dst: array<u32, 8>;
         @compute @workgroup_size(8) fn cs_main(@builtin(local_invocation_index) i: u32) {
             line[i] = i;
             workgroupBarrier();
             dst = line;
         }",
    );
    assert!(shared.contains(&buffer));
}

#[test]
fn wide_bindings() {
    let mut source = String::new();
    let mut sum = String::from("0u");
    for i in 0..3 {
        source += &format!("@group(0) @binding({i}) var<uniform> v{i}: u32;\n");
    }
    for i in 3..24 {
        source += &format!("@group(0) @binding({i}) var t{i}: texture_2d<f32>;\n");
        sum += &format!(" + textureDimensions(t{i}).x");
    }
    for i in 24..40 {
        source += &format!("@group(0) @binding({i}) var<storage,read> b{i}: array<u32>;\n");
        sum += &format!(" + b{i}[0]");
    }
    source += "@vertex fn vs_main() -> @builtin(position) vec4f { return vec4f(f32(v0+v1+v2)); }";
    source +=
        &format!("@fragment fn fs_main() -> @location(0) vec4f {{ return vec4f(f32({sum})); }}");
    for target in [SPV, MSL] {
        let (vs, _) = compile(&source, target, VERTEX).unwrap();
        let (fs, _) = compile(&source, target, FRAGMENT).unwrap();
        assert_eq!((vs.nbindings, fs.nbindings), (3, 37));
        let last = fs.bindings[36];
        assert_eq!((last.binding, last.kind), (39, STORAGE));
        assert_eq!(last.slot, if target == MSL { 15 } else { 39 });
        let invalid = source.replace("binding(39)", "binding(64)");
        assert!(compile(&invalid, target, FRAGMENT).is_err());
    }
}
