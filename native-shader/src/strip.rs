//! Many short strips as one list of triangles. A device starts afresh for
//! every instance, so a million instances of four vertices cost about twice
//! as much as the same vertices in one indexed draw (Apple M4). The entry
//! point written here takes both numbers out of the index and reads instance
//! attributes from their buffer itself.
use crate::{Result, Shader};
use naga::{
    AddressSpace, ArraySize, BinaryOperator, Binding, Block, BuiltIn, Expression, Function,
    FunctionArgument, GlobalVariable, Handle, Literal, Module, ResourceBinding, Scalar, ScalarKind,
    Span, Statement, StorageAccess, Type, TypeInner,
};

/// Log2 of the indices an instance has, more than the vertices of any strip
/// the floor draws this way.
const PLACES: u32 = 4;
/// No binding of a program can have these numbers: the instance attributes,
/// and the draw's first vertex.
pub const INSTANCES: ResourceBinding = ResourceBinding {
    group: 0,
    binding: 64,
};
pub const FIRST: ResourceBinding = ResourceBinding {
    group: 0,
    binding: 65,
};
/// Words in the largest buffer. The floor checks every draw against the real
/// size, a constant one only satisfies the shader language.
pub const WORDS: u32 = 64 * 1024 * 1024;

struct Writer {
    function: Function,
    buffer: Option<Handle<GlobalVariable>>,
    vertex: Handle<Expression>,
    instance: Handle<Expression>,
    /// The first word of this instance's attributes
    base: Handle<Expression>,
}

impl Writer {
    fn constant(&mut self, value: u32) -> Handle<Expression> {
        self.function
            .expressions
            .append(Expression::Literal(Literal::U32(value)), Span::UNDEFINED)
    }
    fn add(&mut self, e: Expression) -> Handle<Expression> {
        let at = self.function.expressions.append(e, Span::UNDEFINED);
        self.function.body.push(
            Statement::Emit(naga::Range::new_from_bounds(at, at)),
            Span::UNDEFINED,
        );
        at
    }
    fn math(&mut self, op: BinaryOperator, left: Handle<Expression>, right: u32) -> Handle<Expression> {
        let right = self.constant(right);
        self.add(Expression::Binary { op, left, right })
    }
    fn attribute_word(&mut self, offset: u32, kind: ScalarKind) -> Result<Handle<Expression>> {
        let index = self.math(BinaryOperator::Add, self.base, offset);
        let buffer = self.buffer.ok_or("a location without an attribute")?;
        let base = self
            .function
            .expressions
            .append(Expression::GlobalVariable(buffer), Span::UNDEFINED);
        let pointer = self.add(Expression::Access { base, index });
        let value = self.add(Expression::Load { pointer });
        if kind == ScalarKind::Uint {
            return Ok(value);
        }
        Ok(self.add(Expression::As {
            expr: value,
            kind,
            convert: None,
        }))
    }
    /// One input of the program's entry point, by its binding.
    fn input(
        &mut self,
        ty: Handle<Type>,
        inner: &TypeInner,
        binding: &Binding,
        offsets: &[u32; 16],
    ) -> Result<Handle<Expression>> {
        match *binding {
            Binding::BuiltIn(BuiltIn::VertexIndex) => Ok(self.vertex),
            Binding::BuiltIn(BuiltIn::InstanceIndex) => Ok(self.instance),
            Binding::Location { location, .. } => {
                let offset = offsets[location as usize];
                match *inner {
                    TypeInner::Scalar(s) => self.attribute_word(offset, s.kind),
                    TypeInner::Vector { size, scalar } => {
                        let components = (0..size as u32)
                            .map(|k| self.attribute_word(offset + k, scalar.kind))
                            .collect::<Result<_>>()?;
                        Ok(self.add(Expression::Compose { ty, components }))
                    }
                    _ => Err("not an attribute".into()),
                }
            }
            _ => Err("a strip shader with another input".into()),
        }
    }
}

/// `inputs`: the attribute code of every location, all of them for each instance.
pub fn rewrite(module: &Module, inputs: &[u32; 16]) -> Result<Shader> {
    let mut module = module.clone();
    let mut offsets = [0; 16];
    let mut stride = 0;
    for (offset, &code) in offsets.iter_mut().zip(inputs) {
        *offset = stride;
        stride += if code > 4 { 1 } else { code };
    }
    let mut inner = std::mem::take(&mut module.entry_points[0].function);

    let word = module.types.insert(
        Type {
            name: None,
            inner: TypeInner::Scalar(Scalar::U32),
        },
        Span::UNDEFINED,
    );
    let words = module.types.insert(
        Type {
            name: None,
            inner: TypeInner::Array {
                base: word,
                size: ArraySize::Constant(WORDS.try_into().unwrap()),
                stride: 4,
            },
        },
        Span::UNDEFINED,
    );
    let buffer = if stride == 0 {
        None
    } else {
        Some(module.global_variables.append(
            GlobalVariable {
                name: Some("strip_instances".into()),
                space: AddressSpace::Storage {
                    access: StorageAccess::LOAD,
                },
                binding: Some(INSTANCES),
                ty: words,
                init: None,
                memory_decorations: Default::default(),
            },
            Span::UNDEFINED,
        ))
    };
    let first = module.global_variables.append(
        GlobalVariable {
            name: Some("strip_first".into()),
            space: AddressSpace::Uniform,
            binding: Some(FIRST),
            ty: word,
            init: None,
            memory_decorations: Default::default(),
        },
        Span::UNDEFINED,
    );
    let mut function = Function {
        name: inner.name.take(),
        arguments: vec![FunctionArgument {
            name: Some("strip_index".into()),
            ty: word,
            binding: Some(Binding::BuiltIn(BuiltIn::VertexIndex)),
        }],
        result: inner.result.clone(),
        body: Block::new(),
        ..Default::default()
    };
    let index = function
        .expressions
        .append(Expression::FunctionArgument(0), Span::UNDEFINED);
    let mut w = Writer {
        function,
        buffer,
        vertex: index,
        instance: index,
        base: index,
    };
    let vertex = w.math(BinaryOperator::And, index, (1 << PLACES) - 1);
    let pointer = w
        .function
        .expressions
        .append(Expression::GlobalVariable(first), Span::UNDEFINED);
    let first = w.add(Expression::Load { pointer });
    w.vertex = w.add(Expression::Binary {
        op: BinaryOperator::Add,
        left: first,
        right: vertex,
    });
    w.instance = w.math(BinaryOperator::ShiftRight, index, PLACES);
    if stride > 0 {
        w.base = w.math(BinaryOperator::Multiply, w.instance, stride);
    }
    let mut arguments = Vec::new();
    let mut instanced = stride > 0;
    for arg in &mut inner.arguments {
        let ty = module.types[arg.ty].inner.clone();
        let mut see = |b: &Binding| instanced |= *b == Binding::BuiltIn(BuiltIn::InstanceIndex);
        if let Some(binding) = arg.binding.take() {
            see(&binding);
            arguments.push(w.input(arg.ty, &ty, &binding, &offsets)?);
        } else if let TypeInner::Struct { members, .. } = &ty {
            let mut components = Vec::new();
            for m in members {
                let binding = m.binding.as_ref().ok_or("an input without a binding")?;
                see(binding);
                components.push(w.input(m.ty, &module.types[m.ty].inner, binding, &offsets)?);
            }
            arguments.push(w.add(Expression::Compose {
                ty: arg.ty,
                components,
            }));
        } else {
            return Err("an input without a binding".into());
        }
    }
    if !instanced {
        return Err("the strip is the same for every instance".into());
    }
    if let Some(result) = &mut inner.result {
        result.binding = None;
    }
    inner.name = Some("strip_vertex".into());
    let called = module.functions.append(inner, Span::UNDEFINED);
    let value = w
        .function
        .expressions
        .append(Expression::CallResult(called), Span::UNDEFINED);
    w.function.body.push(
        Statement::Call {
            function: called,
            arguments,
            result: Some(value),
        },
        Span::UNDEFINED,
    );
    w.function
        .body
        .push(Statement::Return { value: Some(value) }, Span::UNDEFINED);
    module.entry_points[0].function = w.function;
    let info = crate::validator()
        .validate(&module)
        .map_err(|e| e.into_inner().to_string())?;
    Ok(Shader { module, info })
}
