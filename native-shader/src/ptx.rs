//! Small, loop-free CUDA backend for validated Naga IR. Only numeric
//! literals, compiler-assigned register/label indices and checked binding
//! numbers enter PTX. The host supplies all addresses at launch.
use super::{copy_data, parse, CbShader, Resource, Result, STORAGE, STORAGE_RW};
use naga::{
    valid::FunctionInfo, AddressSpace, ArraySize, BinaryOperator as B, Binding, BuiltIn,
    Expression as E, Function, Handle, Literal, MathFunction as M, Module, Scalar, ScalarKind as K,
    ShaderStage, Statement as S, StorageAccess, TypeInner, UnaryOperator as U,
};
use std::fmt::{self, Write};

const HEADER: &str = ".version 6.0
.target sm_50
.address_size 64
.visible .entry cs_main(
    .param .u64 B0, .param .u64 B1, .param .u64 B2, .param .u64 B3,
    .param .u64 B4, .param .u64 B5, .param .u64 B6, .param .u64 B7,
    .param .u32 N
)
.reqntid 256, 1, 1
{
    .reg .pred %p;
    .reg .b64 %base<8>, %addr;
    .reg .b32 %r<";
const GUARD: &str = ">;
    mov.u32 %r0, %ctaid.x;
    mov.u32 %r1, %tid.x;
    mad.lo.u32 %r0, %r0, 256, %r1;
    mov.u32 %r1, 0;
    ld.param.u32 %r2, [N];
    setp.gt.u32 %p, %r2, 16777216;
    @%p ret;
    setp.ge.u32 %p, %r0, %r2;
    @%p ret;
";

type Expr = Handle<E>;
#[derive(Clone, Copy)]
struct Reg(u32);
impl fmt::Display for Reg {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        write!(f, "%r{}", self.0)
    }
}
const ID: Reg = Reg(0);
const ZERO: Reg = Reg(1);
const COUNT: Reg = Reg(2);
type Value = Vec<Reg>;

struct Writer<'a> {
    module: &'a Module,
    fun: &'a Function,
    info: &'a FunctionInfo,
    code: String,
    regs: u32,
    labels: u32,
    stores: u32,
    values: Vec<Value>,
    locals: Vec<Reg>,
}

pub(super) fn compile(source: &str, out: &mut CbShader) -> Result<()> {
    if source.len() > 65536 {
        return Err("CUDA shader exceeds 64 KiB".into());
    }
    let shader = parse(source)?;
    let module = &shader.module;
    let [ep] = module.entry_points.as_slice() else {
        return Err("CUDA requires exactly one compute entry point".into());
    };
    let fun = &ep.function;
    if ep.name != "cs_main"
        || ep.stage != ShaderStage::Compute
        || ep.workgroup_size != [256, 1, 1]
        || fun.arguments.len() != 1
        || fun.arguments[0].binding != Some(Binding::BuiltIn(BuiltIn::GlobalInvocationId))
    {
        return Err("expected @compute @workgroup_size(256) fn cs_main(@builtin(global_invocation_id) id: vec3u)".into());
    }
    if !module.functions.is_empty() || !module.overrides.is_empty() {
        return Err("CUDA shaders cannot use helper functions or overrides".into());
    }
    if fun.expressions.len() > 512
        || fun.local_variables.len() > 64
        || module.global_variables.len() > 8
    {
        return Err("CUDA shader exceeds 512 expressions, 64 locals or 8 bindings".into());
    }
    let info = shader.info.get_entry_point(0);
    let mut writer = Writer {
        module,
        fun,
        info,
        code: String::new(),
        regs: 3,
        labels: 0,
        stores: 0,
        values: vec![Vec::new(); fun.expressions.len()],
        locals: Vec::new(),
    };
    for (h, var) in module.global_variables.iter() {
        let error =
            "CUDA requires group 0 bindings 0..7 of storage array<f32>, array<i32> or array<u32>";
        let AddressSpace::Storage { access } = var.space else {
            return Err(error.into());
        };
        let TypeInner::Array {
            base,
            size: ArraySize::Dynamic,
            stride: 4,
        } = module.types[var.ty].inner
        else {
            return Err(error.into());
        };
        let key = var.binding.ok_or(error)?;
        if key.group != 0
            || key.binding >= 8
            || !matches!(
                module.types[base].inner,
                TypeInner::Scalar(Scalar::F32 | Scalar::U32 | Scalar::I32)
            )
        {
            return Err(error.into());
        }
        if info[h].is_empty() {
            continue;
        }
        let b = key.binding;
        let kind = if access.contains(StorageAccess::STORE) {
            STORAGE_RW
        } else {
            STORAGE
        };
        out.bindings[out.nbindings as usize] = Resource {
            binding: b,
            kind,
            min_bytes: 4,
            slot: b,
            size_index: -1,
            ..Default::default()
        };
        out.nbindings += 1;
        writeln!(writer.code, "    ld.param.u64 %base{b}, [B{b}];").unwrap();
    }
    out.bindings[..out.nbindings as usize].sort_unstable_by_key(|b| b.binding);
    for (h, e) in fun.expressions.iter() {
        if matches!(
            e,
            E::Literal(_) | E::ZeroValue(_) | E::Constant(_) | E::FunctionArgument(_)
        ) {
            writer.expression(h)?;
        }
    }
    for (_, local) in fun.local_variables.iter() {
        if !matches!(module.types[local.ty].inner, TypeInner::Scalar(_)) {
            return Err("CUDA local variables must be scalar".into());
        }
        let init = match local.init {
            Some(h) => writer.scalar(h)?,
            None => ZERO,
        };
        let r = writer.op("mov.b32", init);
        writer.locals.push(r);
    }
    writer.block(&fun.body, 0)?;
    if writer.stores == 0 {
        return Err("CUDA shader must write at least one storage array".into());
    }
    if !writer.code.ends_with("    ret;\n") {
        writer.code.push_str("    ret;\n");
    }
    let ptx = format!("{HEADER}{}{GUARD}{}}}\n", writer.regs, writer.code);
    if ptx.len() > 65536 {
        return Err("generated CUDA program exceeds 64 KiB".into());
    }
    out.entry[..7].copy_from_slice(b"cs_main");
    out.workgroup = ep.workgroup_size;
    copy_data(out, ptx.as_bytes())
}

impl Writer<'_> {
    fn op(&mut self, instruction: &str, operands: impl fmt::Display) -> Reg {
        let r = Reg(self.regs);
        self.regs += 1;
        writeln!(self.code, "    {instruction} {r}, {operands};").unwrap();
        r
    }
    fn literal(&mut self, lit: Literal) -> Result<Reg> {
        let bits = match lit {
            Literal::F32(n) => n.to_bits(),
            Literal::I32(n) => n as u32,
            Literal::U32(n) => n,
            Literal::Bool(b) => b as u32,
            _ => return Err("CUDA needs 32-bit values".into()),
        };
        Ok(self.op("mov.b32", format_args!("0x{bits:08x}")))
    }
    fn value(&self, h: Expr) -> Result<&[Reg]> {
        let v = &self.values[h.index()];
        if v.is_empty() {
            return Err("unsupported CUDA value or pointer".into());
        }
        Ok(v)
    }
    fn scalar(&self, h: Expr) -> Result<Reg> {
        let [r] = self.value(h)? else {
            return Err("expected a scalar CUDA value".into());
        };
        Ok(*r)
    }
    fn kind(&self, h: Expr) -> Result<K> {
        match *self.info[h].ty.inner_with(&self.module.types) {
            TypeInner::Scalar(s) | TypeInner::Vector { scalar: s, .. } => Ok(s.kind),
            _ => Err("CUDA supports scalars and vectors only".into()),
        }
    }
    fn binding(&self, h: Expr) -> Result<u32> {
        let E::GlobalVariable(g) = self.fun.expressions[h] else {
            return Err("expected a CUDA storage array".into());
        };
        if self.info[g].is_empty() {
            return Err("unused CUDA storage array".into());
        }
        Ok(self.module.global_variables[g].binding.unwrap().binding)
    }
    // Every memory operation reconstructs its address from a checked slot.
    // Negative signed indices fail the unsigned comparison too.
    fn address(&mut self, pointer: Expr) -> Result<()> {
        let (base, i) = match self.fun.expressions[pointer] {
            E::Access { base, index } => (base, self.scalar(index)?),
            E::AccessIndex { base, index } => (base, self.literal(Literal::U32(index))?),
            _ => return Err("expected an indexed CUDA storage array".into()),
        };
        let b = self.binding(base)?;
        writeln!(
            self.code,
            "    setp.lt.u32 %p, {i}, {COUNT};
    @%p mul.wide.u32 %addr, {i}, 4;
    @%p add.u64 %addr, %base{b}, %addr;"
        )
        .unwrap();
        Ok(())
    }
    fn block(&mut self, block: &naga::Block, depth: u32) -> Result<()> {
        if depth > 16 {
            return Err("CUDA block nesting exceeds 16".into());
        }
        for statement in block {
            match statement {
                S::Emit(range) => {
                    for h in range.clone() {
                        self.expression(h)?;
                    }
                }
                S::Block(b) => self.block(b, depth + 1)?,
                S::If {
                    condition,
                    accept,
                    reject,
                } => {
                    let id = self.labels;
                    self.labels += 1;
                    let c = self.scalar(*condition)?;
                    writeln!(
                        self.code,
                        "    setp.eq.u32 %p, {c}, 0;\n    @%p bra ELSE{id};"
                    )
                    .unwrap();
                    self.block(accept, depth + 1)?;
                    writeln!(self.code, "    bra END{id};\nELSE{id}:").unwrap();
                    self.block(reject, depth + 1)?;
                    writeln!(self.code, "END{id}:").unwrap();
                }
                S::Return { value: None } => self.code.push_str("    ret;\n"),
                S::Store { pointer, value } => {
                    let r = self.scalar(*value)?;
                    if let E::LocalVariable(l) = self.fun.expressions[*pointer] {
                        writeln!(self.code, "    mov.b32 {}, {r};", self.locals[l.index()])
                            .unwrap();
                    } else {
                        self.address(*pointer)?;
                        writeln!(self.code, "    @%p st.global.b32 [%addr], {r};").unwrap();
                        self.stores += 1;
                    }
                }
                _ => return Err(
                    "unsupported CUDA statement (no loops, switches, calls, atomics or barriers)"
                        .into(),
                ),
            }
            if self.code.len() > 65536 {
                return Err("generated CUDA program exceeds 64 KiB".into());
            }
        }
        Ok(())
    }
    fn expression(&mut self, h: Expr) -> Result<()> {
        let value = match self.fun.expressions[h] {
            E::FunctionArgument(0) => vec![ID, ZERO, ZERO],
            E::Literal(l) => vec![self.literal(l)?],
            E::Constant(c) => match self.module.global_expressions[self.module.constants[c].init] {
                E::Literal(l) => vec![self.literal(l)?],
                _ => return Err("CUDA supports scalar literal constants only".into()),
            },
            E::ZeroValue(ty) => match self.module.types[ty].inner {
                TypeInner::Scalar(_) => vec![ZERO],
                TypeInner::Vector { size, .. } => vec![ZERO; size as usize],
                _ => return Err("unsupported CUDA zero value".into()),
            },
            E::Compose { ty, ref components } => {
                if !matches!(self.module.types[ty].inner, TypeInner::Vector { .. }) {
                    return Err("CUDA only supports vector constructors".into());
                }
                let mut lanes = Vec::new();
                for &c in components {
                    lanes.extend_from_slice(self.value(c)?);
                }
                lanes
            }
            E::Splat { size, value } => vec![self.scalar(value)?; size as usize],
            E::Swizzle {
                size,
                vector,
                pattern,
            } => {
                let v = self.value(vector)?;
                pattern[..size as usize]
                    .iter()
                    .map(|&c| v[c as usize])
                    .collect()
            }
            E::AccessIndex { base, index }
                if !matches!(self.fun.expressions[base], E::GlobalVariable(_)) =>
            {
                vec![*self
                    .value(base)?
                    .get(index as usize)
                    .ok_or("unsupported CUDA vector index")?]
            }
            E::Access { base, .. } | E::AccessIndex { base, .. } => {
                self.binding(base)?;
                return Ok(());
            }
            E::ArrayLength(base) => {
                self.binding(base)?;
                vec![COUNT]
            }
            E::Load { pointer } => {
                let r = if let E::LocalVariable(l) = self.fun.expressions[pointer] {
                    self.op("mov.b32", self.locals[l.index()])
                } else {
                    self.address(pointer)?;
                    let r = self.op("mov.b32", 0);
                    writeln!(self.code, "    @%p ld.global.b32 {r}, [%addr];").unwrap();
                    r
                };
                vec![r]
            }
            E::Unary { op, expr } => {
                let instruction = match (op, self.kind(expr)?) {
                    (U::Negate, K::Float) => "neg.f32",
                    (U::Negate, K::Sint) => "neg.s32",
                    (U::BitwiseNot, _) => "not.b32",
                    (U::LogicalNot, _) => "xor.b32",
                    _ => return Err("unsupported CUDA unary expression".into()),
                };
                self.value(expr)?
                    .to_vec()
                    .into_iter()
                    .map(|r| {
                        if op == U::LogicalNot {
                            self.op(instruction, format_args!("{r}, 1"))
                        } else {
                            self.op(instruction, r)
                        }
                    })
                    .collect()
            }
            E::As {
                expr,
                kind,
                convert,
            } => {
                let from = self.kind(expr)?;
                let lanes = self.value(expr)?.to_vec();
                if convert.is_none()
                    || from == kind
                    || matches!((from, kind), (K::Uint, K::Sint) | (K::Sint, K::Uint))
                {
                    lanes
                } else {
                    let cvt = match (from, kind) {
                        (K::Float, K::Sint) => "cvt.rzi.s32.f32",
                        (K::Float, K::Uint) => "cvt.rzi.u32.f32",
                        (K::Sint, K::Float) => "cvt.rn.f32.s32",
                        (K::Uint, K::Float) => "cvt.rn.f32.u32",
                        _ => return Err("unsupported CUDA conversion".into()),
                    };
                    lanes.into_iter().map(|r| self.op(cvt, r)).collect()
                }
            }
            E::Binary { op, left, right } => {
                let kind = self.kind(left)?;
                let n = self.value(left)?.len().max(self.value(right)?.len());
                let mut v = Vec::new();
                for i in 0..n {
                    v.push(self.binary(op, kind, self.lane(left, i)?, self.lane(right, i)?)?);
                }
                v
            }
            E::Select {
                condition,
                accept,
                reject,
            } => {
                let mut v = Vec::new();
                for i in 0..self.value(accept)?.len() {
                    let c = self.lane(condition, i)?;
                    let a = self.lane(accept, i)?;
                    let b = self.lane(reject, i)?;
                    writeln!(self.code, "    setp.ne.u32 %p, {c}, 0;").unwrap();
                    v.push(self.op("selp.b32", format_args!("{a}, {b}, %p")));
                }
                v
            }
            E::Math {
                fun,
                arg,
                arg1,
                arg2,
                ..
            } => {
                let kind = self.kind(arg)?;
                let mut v = Vec::new();
                for i in 0..self.value(arg)?.len() {
                    let x = self.lane(arg, i)?;
                    let y = arg1.map(|h| self.lane(h, i)).transpose()?.unwrap_or(ZERO);
                    let z = arg2.map(|h| self.lane(h, i)).transpose()?.unwrap_or(ZERO);
                    if fun == M::Dot {
                        let p = self.binary(B::Multiply, kind, x, y)?;
                        if let Some(acc) = v.pop() {
                            v.push(self.binary(B::Add, kind, acc, p)?);
                        } else {
                            v.push(p);
                        }
                    } else {
                        v.push(self.math(fun, kind, x, y, z)?);
                    }
                }
                v
            }
            _ => return Err("unsupported CUDA expression".into()),
        };
        self.values[h.index()] = value;
        Ok(())
    }
    fn lane(&self, h: Expr, i: usize) -> Result<Reg> {
        let v = self.value(h)?;
        Ok(v[if v.len() == 1 { 0 } else { i }])
    }
    fn binary(&mut self, op: B, kind: K, x: Reg, mut y: Reg) -> Result<Reg> {
        let ty = match kind {
            K::Float => "f32",
            K::Sint => "s32",
            _ => "u32",
        };
        let instruction = match op {
            B::Equal | B::NotEqual | B::Greater | B::GreaterEqual | B::Less | B::LessEqual => {
                let cmp = match op {
                    B::Equal => "eq",
                    B::NotEqual if kind == K::Float => "neu",
                    B::NotEqual => "ne",
                    B::Greater => "gt",
                    B::GreaterEqual => "ge",
                    B::Less => "lt",
                    _ => "le",
                };
                writeln!(self.code, "    setp.{cmp}.{ty} %p, {x}, {y};").unwrap();
                return Ok(self.op("selp.b32", "1, 0, %p"));
            }
            B::Add if kind == K::Float => "add.rn.f32",
            B::Subtract if kind == K::Float => "sub.rn.f32",
            B::Multiply if kind == K::Float => "mul.rn.f32",
            B::Divide if kind == K::Float => "div.rn.f32",
            B::Modulo if kind == K::Float => {
                return Err("CUDA does not support floating remainder".into())
            }
            B::Add => "add.u32",
            B::Subtract => "sub.u32",
            B::Multiply => "mul.lo.u32",
            B::Divide | B::Modulo => {
                // WGSL substitutes 1 for a zero divisor or INT_MIN / -1.
                writeln!(self.code, "    setp.eq.u32 %p, {y}, 0;").unwrap();
                y = self.op("selp.b32", format_args!("1, {y}, %p"));
                if kind == K::Sint {
                    let t = self.op("xor.b32", format_args!("{x}, 0x80000000"));
                    let m = self.op("not.b32", y);
                    let f = self.op("or.b32", format_args!("{t}, {m}"));
                    writeln!(self.code, "    setp.eq.u32 %p, {f}, 0;").unwrap();
                    y = self.op("selp.b32", format_args!("1, {y}, %p"));
                }
                match (op, kind) {
                    (B::Divide, K::Sint) => "div.s32",
                    (B::Divide, _) => "div.u32",
                    (_, K::Sint) => "rem.s32",
                    _ => "rem.u32",
                }
            }
            B::And | B::LogicalAnd => "and.b32",
            B::InclusiveOr | B::LogicalOr => "or.b32",
            B::ExclusiveOr => "xor.b32",
            B::ShiftLeft | B::ShiftRight => {
                y = self.op("and.b32", format_args!("{y}, 31"));
                if op == B::ShiftLeft {
                    "shl.b32"
                } else if kind == K::Sint {
                    "shr.s32"
                } else {
                    "shr.u32"
                }
            }
        };
        Ok(self.op(instruction, format_args!("{x}, {y}")))
    }
    fn math(&mut self, fun: M, kind: K, x: Reg, y: Reg, z: Reg) -> Result<Reg> {
        let ty = match kind {
            K::Float => "f32",
            K::Sint => "s32",
            _ => "u32",
        };
        let unary = match fun {
            M::Min | M::Max | M::Clamp => {
                let op = if fun == M::Min { "min" } else { "max" };
                let r = self.op(&format!("{op}.{ty}"), format_args!("{x}, {y}"));
                if fun == M::Clamp {
                    return Ok(self.op(&format!("min.{ty}"), format_args!("{r}, {z}")));
                }
                return Ok(r);
            }
            M::Mix => {
                let one = self.literal(Literal::F32(1.0))?;
                let inverse = self.binary(B::Subtract, kind, one, z)?;
                let a = self.binary(B::Multiply, kind, x, inverse)?;
                let b = self.binary(B::Multiply, kind, y, z)?;
                return self.binary(B::Add, kind, a, b);
            }
            M::Fma => return Ok(self.op("fma.rn.f32", format_args!("{x}, {y}, {z}"))),
            M::Abs if kind == K::Uint => return Ok(x),
            M::Abs if kind == K::Sint => "abs.s32",
            M::Abs => "abs.f32",
            M::Sqrt => "sqrt.rn.f32",
            M::InverseSqrt => "rsqrt.approx.f32",
            M::Sin => "sin.approx.f32",
            M::Cos => "cos.approx.f32",
            M::Exp => {
                let scale = self.literal(Literal::F32(std::f32::consts::LOG2_E))?;
                let t = self.binary(B::Multiply, kind, x, scale)?;
                return Ok(self.op("ex2.approx.f32", t));
            }
            M::Log | M::Pow => {
                let log = self.op("lg2.approx.f32", x);
                if fun == M::Log {
                    let scale = self.literal(Literal::F32(std::f32::consts::LN_2))?;
                    return self.binary(B::Multiply, kind, log, scale);
                }
                let exponent = self.binary(B::Multiply, kind, log, y)?;
                return Ok(self.op("ex2.approx.f32", exponent));
            }
            M::Fract => {
                let floor = self.op("cvt.rmi.f32.f32", x);
                return self.binary(B::Subtract, kind, x, floor);
            }
            M::Exp2 => "ex2.approx.f32",
            M::Log2 => "lg2.approx.f32",
            M::Ceil => "cvt.rpi.f32.f32",
            M::Floor => "cvt.rmi.f32.f32",
            M::Trunc => "cvt.rzi.f32.f32",
            M::Round => "cvt.rni.f32.f32",
            M::Saturate => "cvt.sat.f32.f32",
            _ => return Err(format!("unsupported CUDA math operation {fun:?}")),
        };
        Ok(self.op(unary, x))
    }
}
