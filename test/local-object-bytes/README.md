# local-object-bytes

Kernels that write a local object through its declared type and read it back as another type of the same size, as
C++ code that reinterprets an object's storage does:

- `bytes_as_int` stores four bytes into a local `[4 x i8]` and loads one `i32`;
- `halves_as_int` stores two halves into a local `[2 x half]` and loads one `i32`;
- `mixed_as_vector` stores two shorts and a float into element 0 of a local `[2 x { i16, i16, float }]` and loads one
  `<2 x i32>` from the array.

The objects are written at an index the kernel reads from its input, so that the LLVM passes Iridium runs cannot
turn them into SSA values. A local variable has no address to re-type in SPIR-V. Iridium reads the declared type, lays its scalars out at
their offsets and assembles each scalar of the loaded type from the bytes at its own offset (little-endian, as Apple
GPUs are). Before, these loads failed to translate with "load reinterprets a local or constant object". The test
runs each kernel once and compares the words it wrote with what `shadersrc/local-object-bytes.ll` computes, and
validates the translation with spirv-val.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/local-object-bytes.ll` is hand-written AIR, and the .metallib wraps it in
the MTLB container Iridium reads:

    llvm-as shadersrc/local-object-bytes.ll -o local-object-bytes.air
    ../air-ops/make-metallib.py local-object-bytes.air local-object-bytes.metallib kernel:bytes_as_int kernel:halves_as_int kernel:mixed_as_vector

The semantics of `alloca`, `load` and `store` are those of the LLVM Language Reference Manual
(<https://llvm.org/docs/LangRef.html>).
