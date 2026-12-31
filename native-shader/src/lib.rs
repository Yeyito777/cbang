//! Cbang's WGSL front end for the two native graphics devices. See src/gpu_shader.h.
#![cfg(any(test, target_os = "linux", target_os = "windows", target_os = "macos"))]

use naga::{
    proc::{BoundsCheckPolicies, BoundsCheckPolicy},
    valid::{Capabilities, ModuleInfo, ValidationFlags, Validator},
    AddressSpace, Binding, ImageClass, ImageDimension, Module, ScalarKind, ShaderStage,
    StorageAccess, TypeInner,
};

use std::ffi::{c_char, c_int, c_void};
use std::{cell::Cell, panic, ptr, rc::Rc, slice, str};

// Keep in sync with src/gpu_shader.h.
const MAX_BINDINGS: usize = 64;
const SPV: c_int = 1;
const MSL: c_int = 2;
const VERTEX: c_int = 1;
const FRAGMENT: c_int = 2;
const COMPUTE: c_int = 4;
const POINT_VERTEX: c_int = 8;
const STRIP_VERTEX: c_int = 16;
const UNIFORM: u32 = 1;
const STORAGE: u32 = 2;
const STORAGE_RW: u32 = 3;
const TEXTURE: u32 = 4;
const SAMPLER: u32 = 5;
const COMPARISON: u32 = 6;
const MSL_SIZES: u8 = 28;
#[cfg(any(test, target_os = "macos"))]
const MSL_VERTICES: u8 = 29;
#[cfg(any(test, target_os = "macos"))]
const MSL_INSTANCES: u8 = 30;

#[derive(Default, Clone, Copy)]
#[repr(C)]
struct Resource {
    binding: u32,
    kind: u32,
    min_bytes: u32,
    dimension: u32,
    depth: u32,
    slot: u32,
    size_index: i32,
}

#[repr(C)]
pub struct CbShader {
    data: *mut c_void,
    bytes: usize,
    entry: [u8; 128],
    workgroup: [u32; 3],
    nshared: u32,
    shared: [u32; 16],
    nbindings: u32,
    nsizes: u32,
    bindings: [Resource; MAX_BINDINGS],
    inputs: [u32; 16],
    outputs: u32,
    writes_depth: u32,
}

type Result<T> = std::result::Result<T, String>;

struct Shader {
    module: Module,
    info: ModuleInfo,
}

// A shader is normally validated and then translated once per stage on
// the same thread. Keep at most one checked module through the vertex
// stage. The loader and game have separate slots. Compare the full text
// because the caller can reuse its source buffer for the next shader.
thread_local! {
    static LAST_SHADER: Cell<Option<(Box<str>, Rc<Shader>)>> = const { Cell::new(None) };
}

fn validated(source: &str, keep: bool) -> Result<Rc<Shader>> {
    let (text, shader) = match LAST_SHADER.take() {
        Some((text, shader)) if text.as_ref() == source => (text, shader),
        _ if keep => (source.into(), Rc::new(parse(source)?)),
        _ => return parse(source).map(Rc::new),
    };
    if keep {
        LAST_SHADER.set(Some((text, Rc::clone(&shader))));
    }
    Ok(shader)
}

fn parse(source: &str) -> Result<Shader> {
    let module = naga::front::wgsl::parse_str(source).map_err(|e| e.emit_to_string(source))?;
    // Naga's validator indexes a bit set by @location. Reject impossible
    // locations before making it allocate that set from untrusted input.
    let check = |binding: &Option<Binding>| {
        if let Some(Binding::Location { location: 16.., .. }) = binding {
            return Err("shader location exceeds the GPU limit".to_string());
        }
        Ok(())
    };
    for (_, ty) in module.types.iter() {
        if let TypeInner::Struct { members, .. } = &ty.inner {
            for member in members {
                check(&member.binding)?;
            }
        }
    }
    for ep in &module.entry_points {
        for arg in &ep.function.arguments {
            check(&arg.binding)?;
        }
        if let Some(output) = &ep.function.result {
            check(&output.binding)?;
        }
    }
    let info = validator()
        .validate(&module)
        .map_err(|e| e.emit_to_string(source))?;
    Ok(Shader { module, info })
}

fn validator() -> Validator {
    Validator::new(ValidationFlags::all(), Capabilities::default())
}

fn bounds() -> BoundsCheckPolicies {
    use BoundsCheckPolicy::Restrict;
    BoundsCheckPolicies {
        index: Restrict,
        buffer: Restrict,
        image_load: Restrict,
        binding_array: Restrict,
    }
}

#[cfg(any(test, target_os = "linux", target_os = "windows"))]
fn spirv(module: &Module, info: &ModuleInfo, points: bool) -> Result<Vec<u32>> {
    use naga::back::spv;

    let ep = &module.entry_points[0];
    let mut options = spv::Options {
        bounds_check_policies: bounds(),
        force_loop_bounding: true,
        fake_missing_bindings: false,
        ..Default::default()
    };
    // WGSL, like Metal, has Y up in clip space. Vulkan uses a positive
    // viewport and the vertex shader flips Y.
    options
        .flags
        .insert(spv::WriterFlags::ADJUST_COORDINATE_SPACE);
    options
        .flags
        .set(spv::WriterFlags::FORCE_POINT_SIZE, points);
    for (_, var) in module.global_variables.iter() {
        if let Some(key) = var.binding {
            options.binding_map.insert(
                key,
                spv::BindingInfo {
                    descriptor_set: key.group,
                    binding: key.binding,
                    binding_array_size: None,
                },
            );
        }
    }
    let pipe = spv::PipelineOptions {
        shader_stage: ep.stage,
        entry_point: ep.name.clone(),
    };
    let mut words = spv::write_vec(module, info, &options, Some(&pipe)).map_err(|e| e.to_string())?;
    unsigned_image_bounds(&mut words);
    workgroup_layout(&mut words);
    Ok(words)
}

// Naga 29 gives every array a stride and every struct member an offset.
// Vulkan allows neither in workgroup memory without an extension. Leave
// out those that no buffer needs. A type used by both keeps its layout,
// because a copy between the two has to name one type.
#[cfg(any(test, target_os = "linux", target_os = "windows"))]
fn workgroup_layout(words: &mut Vec<u32>) {
    use spirv::{Decoration, Op, StorageClass};
    use std::collections::{HashMap, HashSet};
    let mut parts = HashMap::new();
    let (mut local, mut laid_out) = (Vec::new(), Vec::new());
    let mut at = 5; // SPIR-V header
    while at < words.len() {
        let count = (words[at] >> 16) as usize;
        let args = &words[at + 1..at + count];
        match (Op::from_u32(words[at] & 0xffff), args) {
            (Some(Op::Function), _) => break, // end of declarations
            (Some(Op::TypeArray | Op::TypeRuntimeArray), &[id, ty, ..]) => {
                parts.insert(id, vec![ty]);
            }
            (Some(Op::TypeStruct), &[id, ref members @ ..]) => {
                parts.insert(id, members.to_vec());
            }
            (Some(Op::TypePointer), &[id, _, ty]) => {
                parts.insert(id, vec![ty]);
            }
            (Some(Op::Variable), &[ty, _, class, ..]) => match StorageClass::from_u32(class) {
                Some(StorageClass::Workgroup) => local.push(ty),
                Some(StorageClass::Uniform | StorageClass::StorageBuffer) => laid_out.push(ty),
                _ => {}
            },
            _ => {}
        }
        at += count;
    }
    if local.is_empty() {
        return;
    }
    let reach = |mut next: Vec<u32>| {
        let mut seen = HashSet::new();
        while let Some(id) = next.pop() {
            if seen.insert(id) {
                next.extend(parts.get(&id).into_iter().flatten());
            }
        }
        seen
    };
    let (local, laid_out) = (reach(local), reach(laid_out));
    let mut at = 5;
    while at < words.len() {
        let count = (words[at] >> 16) as usize;
        let args = &words[at + 1..at + count];
        let (id, kind) = match (Op::from_u32(words[at] & 0xffff), args) {
            (Some(Op::Function), _) => break,
            (Some(Op::Decorate), &[id, kind, ..]) => (id, kind),
            (Some(Op::MemberDecorate), &[id, _, kind, ..]) => (id, kind),
            _ => (0, 0),
        };
        let layout = matches!(
            Decoration::from_u32(kind),
            Some(Decoration::ArrayStride | Decoration::Offset | Decoration::MatrixStride | Decoration::ColMajor)
        );
        if layout && local.contains(&id) && !laid_out.contains(&id) {
            words.drain(at..at + count);
        } else {
            at += count;
        }
    }
}

// Naga 29's write_coordinate_one always splats i32(1), even for the
// vecNu upper bound it emits for textureLoad with unsigned coordinates.
// SPIR-V requires the component type to match exactly. Fix just that
// declaration, keeping the bounds check and all instruction uses intact.
#[cfg(any(test, target_os = "linux", target_os = "windows"))]
fn unsigned_image_bounds(words: &mut Vec<u32>) {
    use spirv::Op;
    let (mut sint, mut uint) = (0, 0);
    let (mut signed_one, mut unsigned_one) = (0, 0);
    let mut unsigned_vectors = [0; 3];
    let mut at = 5; // SPIR-V header
    while at < words.len() {
        let count = (words[at] >> 16) as usize;
        let args = &words[at + 1..at + count];
        match (Op::from_u32(words[at] & 0xffff), args) {
            (Some(Op::Function), _) => break, // end of declarations
            (Some(Op::TypeInt), &[id, 32, 1]) => sint = id,
            (Some(Op::TypeInt), &[id, 32, 0]) => uint = id,
            (Some(Op::TypeVector), &[id, ty, n @ 2..=4]) if ty == uint => {
                unsigned_vectors[n as usize - 2] = id;
            }
            (Some(Op::Constant), &[ty, id, 1]) if ty == sint => signed_one = id,
            (Some(Op::Constant), &[ty, id, 1]) if ty == uint => unsigned_one = id,
            (Some(Op::ConstantComposite), &[ty, _, ref components @ ..])
                if unsigned_vectors.contains(&ty)
                    && components.iter().all(|&c| c == signed_one) =>
            {
                if unsigned_one == 0 {
                    unsigned_one = words[3]; // bound on IDs
                    words[3] += 1;
                    let one = [(4 << 16) | Op::Constant as u32, uint, unsigned_one, 1];
                    words.splice(at..at, one);
                    at += one.len();
                }
                words[at + 3..at + count].fill(unsigned_one);
            }
            _ => {}
        }
        at += count;
    }
}

#[cfg(any(test, target_os = "macos"))]
fn metal(
    module: &Module,
    info: &ModuleInfo,
    bindings: &[Resource],
    points: bool,
) -> Result<(String, String)> {
    use naga::back::msl;

    let mut map = msl::EntryPointResources {
        sizes_buffer: Some(MSL_SIZES),
        ..Default::default()
    };
    for rec in bindings {
        let key = naga::ResourceBinding {
            group: 0,
            binding: rec.binding,
        };
        let mut slot = msl::BindTarget::default();
        let index = rec.slot as u8;
        match rec.kind {
            UNIFORM | STORAGE | STORAGE_RW => {
                slot.buffer = Some(index);
                slot.mutable = rec.kind == STORAGE_RW;
            }
            TEXTURE => slot.texture = Some(index),
            SAMPLER | COMPARISON => slot.sampler = Some(msl::BindSamplerTarget::Resource(index)),
            _ => unreachable!(),
        }
        map.resources.insert(key, slot);
    }
    // Only the strip rewrite declares these.
    for (key, index) in [
        (strip::INSTANCES, MSL_INSTANCES),
        (strip::FIRST, MSL_VERTICES),
    ] {
        let slot = msl::BindTarget {
            buffer: Some(index),
            ..Default::default()
        };
        map.resources.insert(key, slot);
    }
    let ep = &module.entry_points[0];
    let options = msl::Options {
        lang_version: (2, 4),
        per_entry_point_map: [(ep.name.clone(), map)].into(),
        fake_missing_bindings: false,
        bounds_check_policies: bounds(),
        force_loop_bounding: true,
        ..Default::default()
    };
    let pipe = msl::PipelineOptions {
        entry_point: Some((ep.stage, ep.name.clone())),
        allow_and_force_point_size: points,
        vertex_pulling_transform: false,
        vertex_buffer_mappings: Vec::new(),
    };
    let (source, names) =
        msl::write_string(module, info, &options, &pipe).map_err(|e| e.to_string())?;
    let name = names
        .entry_point_names
        .into_iter()
        .next()
        .ok_or("missing Metal entry point")?
        .map_err(|e| e.to_string())?;
    Ok((source, name))
}

fn resources(module: &Module, info: &ModuleInfo, target: c_int, out: &mut CbShader) -> Result<()> {
    let usage = info.get_entry_point(0);
    let (mut buffers, mut textures, mut samplers) = (0, 0, 0);
    let mut shared = 0u64;
    for (handle, var) in module.global_variables.iter() {
        let ty = &module.types[var.ty].inner;
        // Naga writes one uint per unsized global (even unused declarations)
        // in module order into _mslBufferSizes. Slots are independent of this.
        let mut size_index = -1;
        if target == MSL && ty.is_dynamically_sized(&module.types) {
            if out.nsizes >= 64 {
                return Err("too many runtime array sizes".into());
            }
            size_index = out.nsizes as i32;
            out.nsizes += 1;
        }
        if usage[handle].is_empty() {
            continue;
        }
        if var.space == AddressSpace::WorkGroup {
            let bytes = u64::from(ty.size(module.to_ctx())).next_multiple_of(16);
            shared += bytes;
            if shared > 16384 {
                return Err("compute shader needs more than 16 KiB of workgroup storage".into());
            }
            // Naga makes each a threadgroup argument of the Metal kernel, in
            // module order, and Metal reads one without a length as zeros.
            *out.shared
                .get_mut(out.nshared as usize)
                .ok_or("too many workgroup variables")? = bytes as u32;
            out.nshared += 1;
        }
        let Some(key) = var.binding else { continue };
        if key.group != 0 || key.binding >= MAX_BINDINGS as u32 {
            return Err("GPU bindings must be in group 0 with a binding number below 64".into());
        }
        let mut rec = Resource {
            binding: key.binding,
            size_index,
            ..Default::default()
        };
        match var.space {
            AddressSpace::Uniform | AddressSpace::Storage { .. } => {
                rec.kind = match var.space {
                    AddressSpace::Storage { access } if access.contains(StorageAccess::STORE) => {
                        if module.entry_points[0].stage == ShaderStage::Vertex {
                            return Err("a vertex shader cannot bind writable storage".into());
                        }
                        STORAGE_RW
                    }
                    AddressSpace::Storage { .. } => STORAGE,
                    _ => UNIFORM,
                };
                // Includes one element of any runtime array. Both backends
                // require this lower bound before restricting dynamic indices.
                rec.min_bytes = ty.size(module.to_ctx());
                rec.slot = buffers;
                buffers += 1;
            }
            AddressSpace::Handle => match *ty {
                TypeInner::Image {
                    dim,
                    arrayed,
                    class,
                } => {
                    rec.kind = TEXTURE;
                    rec.depth = match class {
                        ImageClass::Sampled {
                            kind: ScalarKind::Float,
                            multi: false,
                        } => 0,
                        ImageClass::Depth { multi: false } => 1,
                        _ => return Err("expected a sampled float or depth texture".into()),
                    };
                    rec.dimension = match (dim, arrayed) {
                        (ImageDimension::D2, false) => 1,
                        (ImageDimension::D2, true) => 2,
                        (ImageDimension::D3, false) => 3,
                        (ImageDimension::Cube, false) => 4,
                        _ => return Err("expected a 2D, 2D array, 3D or cube texture".into()),
                    };
                    rec.slot = textures;
                    textures += 1;
                }
                TypeInner::Sampler { comparison } => {
                    rec.kind = if comparison { COMPARISON } else { SAMPLER };
                    rec.slot = samplers;
                    samplers += 1;
                }
                _ => return Err("unsupported GPU binding".into()),
            },
            _ => return Err("unsupported GPU address space".into()),
        }
        if buffers > MSL_SIZES.into() || samplers > 16 || out.nbindings as usize >= MAX_BINDINGS {
            return Err("too many resources in one shader stage".into());
        }
        if target == SPV {
            rec.slot = rec.binding;
        }
        out.bindings[out.nbindings as usize] = rec;
        out.nbindings += 1;
    }
    out.bindings[..out.nbindings as usize].sort_unstable_by_key(|b| b.binding);
    Ok(())
}

// WGSL permits locations either directly on the parameters/result or
// on members of an interface struct.
fn interface<'a>(
    module: &'a Module,
    ep: &'a naga::EntryPoint,
    input: bool,
) -> Vec<(&'a Binding, &'a TypeInner)> {
    let mut fields = Vec::new();
    let mut add = |binding: &'a Option<Binding>, ty: naga::Handle<naga::Type>| {
        let inner = &module.types[ty].inner;
        if let Some(binding) = binding {
            fields.push((binding, inner));
        } else if let TypeInner::Struct { members, .. } = inner {
            for member in members {
                if let Some(binding) = &member.binding {
                    fields.push((binding, &module.types[member.ty].inner));
                }
            }
        }
    };
    if input {
        for arg in &ep.function.arguments {
            add(&arg.binding, arg.ty);
        }
    } else if let Some(result) = &ep.function.result {
        add(&result.binding, result.ty);
    }
    fields
}

fn entry<'a>(module: &'a Module, stage: ShaderStage, name: &str) -> Result<&'a naga::EntryPoint> {
    module
        .entry_points
        .iter()
        .find(|ep| ep.stage == stage && ep.name == name)
        .ok_or_else(|| format!("shader has no {stage:?} entry point named {name}"))
}

fn check_io(module: &Module, ep: &naga::EntryPoint, out: &mut CbShader) -> Result<()> {
    if ep.stage == ShaderStage::Vertex {
        for (binding, ty) in interface(module, ep, true) {
            if let Binding::Location { location, .. } = *binding {
                let attr = out
                    .inputs
                    .get_mut(location as usize)
                    .ok_or("vertex attribute location too high")?;
                *attr = match ty {
                    TypeInner::Scalar(s) if *s == naga::Scalar::F32 => 1,
                    TypeInner::Scalar(s) if *s == naga::Scalar::U32 => 11,
                    TypeInner::Scalar(s) if *s == naga::Scalar::I32 => 12,
                    TypeInner::Vector { size, scalar } if *scalar == naga::Scalar::F32 => {
                        *size as u32
                    }
                    _ => {
                        return Err(format!(
                            "unsupported vertex attribute type at location {location}"
                        ))
                    }
                };
            }
        }
    } else if ep.stage == ShaderStage::Fragment {
        let vertex = entry(module, ShaderStage::Vertex, "vs_main")?;
        let outputs = interface(module, vertex, false);
        for (binding, ty) in interface(module, ep, true) {
            if let Binding::Location { location, .. } = *binding {
                if !outputs.contains(&(binding, ty)) {
                    return Err(format!(
                        "fragment input at location {location} does not match vs_main"
                    ));
                }
            }
        }
        for (binding, ty) in interface(module, ep, false) {
            match *binding {
                Binding::BuiltIn(naga::BuiltIn::FragDepth) => out.writes_depth = 1,
                Binding::Location { location, .. } => {
                    if !matches!(ty, TypeInner::Scalar(s) | TypeInner::Vector {scalar:s,..} if *s == naga::Scalar::F32)
                    {
                        return Err("fragment color outputs must be floats or float vectors".into());
                    }
                    out.outputs |= 1u32
                        .checked_shl(location)
                        .ok_or("fragment output location too high")?;
                }
                _ => {}
            }
        }
    }
    Ok(())
}

fn translate(source: &str, target: c_int, stage: c_int, out: &mut CbShader) -> Result<()> {
    let (kind, name) = match stage {
        VERTEX | POINT_VERTEX | STRIP_VERTEX => (ShaderStage::Vertex, "vs_main"),
        FRAGMENT => (ShaderStage::Fragment, "fs_main"),
        COMPUTE => (ShaderStage::Compute, "cs_main"),
        _ => return Err("invalid shader stage".into()),
    };
    let shader = validated(source, kind == ShaderStage::Vertex)?;
    let ep = entry(&shader.module, kind, name)?;
    check_io(&shader.module, ep, out)?;
    let (module, info) = naga::back::pipeline_constants::process_overrides(
        &shader.module,
        &shader.info,
        Some((kind, name)),
        &Default::default(),
    )
    .map_err(|e| e.to_string())?;
    if kind == ShaderStage::Compute {
        let [x, y, z] = module.entry_points[0].workgroup_size;
        if x == 0 || y == 0 || z == 0 || x > 256 || y > 256 || z > 64 || x * y * z > 256 {
            return Err(
                "compute workgroup exceeds GPU limits (256 threads, at most 64 in Z)".into(),
            );
        }
        out.workgroup = [x, y, z];
    }
    let points = stage == POINT_VERTEX;
    match target {
        #[cfg(any(test, target_os = "linux", target_os = "windows"))]
        SPV => {
            resources(&module, &info, SPV, out)?;
            let words = spirv(&module, &info, points)?;
            out.entry[..name.len()].copy_from_slice(name.as_bytes());
            copy_data(out, &words)?;
        }
        #[cfg(any(test, target_os = "macos"))]
        MSL => {
            resources(&module, &info, MSL, out)?;
            let bindings = &out.bindings[..out.nbindings as usize];
            let (source, name) = if stage == STRIP_VERTEX {
                let s = strip::rewrite(&module, &out.inputs)?;
                let (source, name) = metal(&s.module, &s.info, bindings, false)?;
                // As Naga itself declares a run-time sized array. Metal's
                // validation wants a buffer to hold all of a declared one.
                (source.replace(&format!("inner[{}]", strip::WORDS), "inner[1]"), name)
            } else {
                metal(&module, &info, bindings, points)?
            };
            if name.len() >= out.entry.len() {
                return Err("Metal entry point name is too long".into());
            }
            out.entry[..name.len()].copy_from_slice(name.as_bytes());
            copy_data(out, source.as_bytes())?;
        }
        _ => return Err("unknown shader target".into()),
    }
    Ok(())
}

// One allocation format for either target. malloc gives Vulkan word
// alignment and allows free to work without knowing the shader stage.
extern "C" {
    fn malloc(size: usize) -> *mut c_void;
    fn free(p: *mut c_void);
}

fn copy_data<T: Copy>(out: &mut CbShader, data: &[T]) -> Result<()> {
    let bytes = std::mem::size_of_val(data);
    unsafe {
        let dst = malloc(bytes + 1).cast::<u8>();
        if dst.is_null() {
            return Err("out of memory for shader code".into());
        }
        ptr::copy_nonoverlapping(data.as_ptr().cast::<u8>(), dst, bytes);
        dst.add(bytes).write(0);
        out.bytes = bytes;
        out.data = dst.cast();
        Ok(())
    }
}

// Pointers and lengths belong to the floor. Neither a malformed shader nor
// an unwinding compiler panic may escape into its C caller.
unsafe fn checked(
    wgsl: *const u8,
    bytes: usize,
    err: *mut c_char,
    cap: usize,
    run: impl FnOnce(&str) -> Result<()>,
) -> c_int {
    let result = panic::catch_unwind(panic::AssertUnwindSafe(|| {
        if wgsl.is_null() || !(1..=1024 * 1024).contains(&bytes) {
            return Err("shader text must be between 1 byte and 1 MB".into());
        }
        // Like cb_textlen, accept fixed-size Cbang byte arrays padded with zeros.
        let text = slice::from_raw_parts(wgsl, bytes);
        let source = str::from_utf8(text.split(|&b| b == 0).next().unwrap_or_default())
            .map_err(|_| "shader text must be UTF-8")?;
        run(source)
    }));
    let message = match &result {
        Ok(Ok(())) => "",
        Ok(Err(message)) => message.as_str(),
        Err(_) => "internal shader compiler error",
    };
    if !err.is_null() && cap > 0 {
        let mut n = message.len().min(cap - 1);
        while !message.is_char_boundary(n) {
            n -= 1;
        }
        ptr::copy_nonoverlapping(message.as_ptr(), err.cast(), n);
        err.add(n).write(0);
    }
    matches!(result, Ok(Ok(()))) as c_int
}

/// # Safety
/// wgsl must be readable for bytes; err must be null or writable for cap.
#[no_mangle]
pub unsafe extern "C" fn cb_shader_validate(
    wgsl: *const u8,
    bytes: usize,
    err: *mut c_char,
    cap: usize,
) -> c_int {
    checked(wgsl, bytes, err, cap, |source| validated(source, true).map(|_| ()))
}

/// # Safety
/// Same buffers as cb_shader_validate, plus a fresh output struct.
#[no_mangle]
pub unsafe extern "C" fn cb_shader_translate(
    wgsl: *const u8,
    bytes: usize,
    target: c_int,
    stage: c_int,
    out: *mut CbShader,
    err: *mut c_char,
    cap: usize,
) -> c_int {
    if !out.is_null() {
        out.write_bytes(0, 1);
    }
    checked(wgsl, bytes, err, cap, |source| {
        translate(
            source,
            target,
            stage,
            out.as_mut().ok_or("missing shader output")?,
        )
    })
}

#[cfg(any(test, target_os = "macos"))]
mod strip;

#[cfg(any(test, target_os = "linux"))]
mod ptx;

#[cfg(any(test, target_os = "linux"))]
/// # Safety
/// Same input, output and error buffers as cb_shader_translate.
#[no_mangle]
pub unsafe extern "C" fn cb_shader_ptx(
    wgsl: *const u8,
    bytes: usize,
    out: *mut CbShader,
    err: *mut c_char,
    cap: usize,
) -> c_int {
    if !out.is_null() {
        out.write_bytes(0, 1);
    }
    checked(wgsl, bytes, err, cap, |source| {
        ptx::compile(source, out.as_mut().ok_or("missing shader output")?)
    })
}

/// # Safety
/// out must be null or the unmodified result of cb_shader_translate.
#[no_mangle]
pub unsafe extern "C" fn cb_shader_free(out: *mut CbShader) {
    if let Some(shader) = out.as_mut() {
        free(shader.data);
        shader.data = ptr::null_mut();
        shader.bytes = 0;
    }
}

#[cfg(test)]
mod tests;
