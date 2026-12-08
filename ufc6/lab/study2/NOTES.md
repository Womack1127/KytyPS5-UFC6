# Uniform views for dynamic-offset scalar loads (KYTY_UNIFORM_DYNAMIC)

Patch: `lab\study2\uniform_dynamic.patch` (diff against `<repo>\src`, apply with
`patch -p1` inside `src`). Files: ShaderRecompiler.h/.cpp, ir/passes/BindingLayout.h/.cpp,
backend/spirv/spirvEmitterMemory.cpp. Default off; no renderer change.

## Design
- `IR::UniformDynamicRead` (BindingLayout.cpp): a `ReadConstBuffer` of a non-coherent ScalarBuffer at a
  NON-immediate offset, when `KYTY_UNIFORM_DYNAMIC` selects the shader. `ConstantOnlyBuffers` counts it
  like `UniformViewRead` (immediate reads), so a buffer read only by scalar loads (immediate and/or
  register offsets) gets a uniform view. Every other requirement is unchanged: not written, not atomic,
  not formatted, no image alias, no indirect table, no other kind of read (unless KYTY_UNIFORM_MIXED).
- `EmitReadConstBuffer`: for such a read of a buffer in the uniform binding:
  ```
  element = (offset>>2) + (mem.offset>>2) + (byte_adjust>>2)      // same as both existing paths
  ubo     = uniform_buffers[b][element]                           // in the header block
  if (!(element < umin(ArrayLength(storage b), 16384)))           // storage range in dwords, view cap
      value = <existing storage path, unchanged: UMin clamp + compare + select>
  value = phi(ubo, storage)
  ```
  The immediate path and the storage path are the same code as before (wrapped in lambdas; emission
  order unchanged, so default-off SPIR-V is byte-identical; checked below).
- Switch values as KYTY_SCALAR_CLAMP (shared parser `ShaderSwitchSelects`): `1` all shaders,
  `cs`/`vs`/`ps` one stage, or comma-separated hash prefixes (e.g. `0df40019`) for bisecting.

## Safety argument
- The guest's bound is the storage view's range: NativeStorageBuffer binds `size + adjustment`
  (rounded down to whole dwords with hardware bounds), starting at the aligned offset; the shader adds
  the adjustment. `OpArrayLength` of that storage descriptor is exactly that range in dwords.
- The uniform view (UniformView) is the same descriptor range from the same offset, capped at 64 KiB.
- The UBO value is used only when `element < min(length, 16384)`: the word is inside the guest range
  AND inside the view, so the UBO returns the same word the storage load would. Every other element
  (past the guest range, past 64 KiB, 4 GiB carries >= 2^30) takes the old storage path, whose
  out-of-range -> 0 semantics (compare + UMin clamp + hardware bounds) are untouched.
- So the device's uniform-range robustness is never relied on for the value. That matters: the bench
  reports `robust alignment 16` (robustUniformBufferAccessSizeAlignment = 16 on the 3090), so a word in
  the last partial 16 bytes past a range would read memory, not zero. (The existing immediate path does
  rely on it; see UniformView's log line.) The header UBO load may be out of range; robustBufferAccess
  makes it harmless and its value is discarded.
- Read-only: same buffer filter as ConstantOnlyBuffers (written/atomic/formatted/alias/indirect).
  Coherent (GLC) loads are excluded as before. Cross-dispatch writes are covered by the renderer's
  existing barriers (SHADER_READ includes uniform reads), as for the immediate path.
- Uniformity is not needed for correctness: a host invocation with a different offset just takes its
  own branch.

## Numbers
(filled in below once the game was closed)
