# CUDA compute shaders

The CUDA translator accepts a data-parallel subset of WGSL. Use one
`cs_main` entry point with the following signature and workgroup size.

```wgsl
@group(0) @binding(0) var<storage, read> samples: array<f32>;
@group(0) @binding(1) var<storage, read_write> result: array<f32>;

@compute @workgroup_size(256)
fn cs_main(@builtin(global_invocation_id) id: vec3u) {
    let i = id.x;
    let pair = vec2f(samples[i], samples[i + 1u]);
    result[i] = mix(pair.x, pair.y, 0.25);
}
```

Pass the **element count** to the dispatch. Every bound buffer must contain
at least that many 32-bit elements. The count determines both the number of
invocations and the length reported by `arrayLength`. The last invocation
above reads zero for its second sample. Out-of-range stores have no effect.
The last block's excess threads exit before touching buffers.

Use group 0, bindings 0 through 7. Each binding is a runtime-sized storage
array of `f32`, `i32` or `u32`, with `read` or `read_write` access. Supply
handles through the highest used slot, with zero in unused slots. At least
one storage write is required. A writable buffer cannot alias another
binding. Design the shader so concurrent invocations never access the same
element when one writes it. Bounds checks do not prevent data races.

Supported operations include

- Scalar variables, literal scalar constants, `let`, vector construction,
  swizzles and static vector indices.
- Integer and float arithmetic, integer remainder, shifts and bitwise
  operators, comparisons, boolean operators, numeric conversions and
  same-width bitcasts.
- `if`, `else`, early return and `select`.
- `dot`, `mix`, `fma`, `min`, `max`, `clamp`, `saturate`, `abs`, `ceil`,
  `floor`, `trunc`, `round`, `fract` and `sqrt`. The functions `sin`, `cos`,
  `inverseSqrt`, `exp`, `exp2`, `log`, `log2` and `pow` use approximate
  hardware instructions.

Loops, switches, helper calls, overrides, matrices, mutable vector locals,
barriers, atomics, textures and shared memory are unsupported. The translator
limits WGSL and generated PTX to 64 KiB each, with up to 512 Naga expressions,
64 local variables and 16 levels of nested blocks. Unsupported kernels
return an error before driver compilation.

## Host contract

`cb_shader_ptx` returns a NUL-terminated PTX module and a sorted list of used
bindings. Release it with `cb_shader_free`. The entry takes eight 64-bit
device addresses in slot order followed by a 32-bit unsigned count. Only the
host supplies these addresses. Pass zero for holes. Launch one-dimensional
blocks of 256 threads, rounding the block count up. The PTX count guard is
16,777,216 elements. The floor's 16 MiB buffer limit caps actual dispatches
at 4,194,304 elements.
