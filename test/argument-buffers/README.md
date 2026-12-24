# argument-buffers

A kernel that takes an argument buffer (`air.indirect_buffer`) and reads every kind of member from it: inline
constants, device pointers, a nested structure with a pointer, a texture and a sampler, an array of textures that
each thread indexes, a nil texture (`is_null_texture`), and a pointer to a second argument buffer whose texture it
writes. The host fills both argument buffers by hand, as Metal lets an app do on a Tier 2 device: a pointer member
holds a buffer's `gpuAddress` (plus an offset), a texture or sampler member its `gpuResourceID`, and the textures and
buffers the kernel reaches only through the argument buffer are declared with `useResource`. The host checks what
each thread wrote, and the texels it wrote.

`argument-buffers.metallib` is built from the hand-written `shadersrc/argument-buffers.ll`:

    llvm-as-19 shadersrc/argument-buffers.ll -o argument-buffers.air
    ../air-ops/make-metallib.py argument-buffers.air argument-buffers.metallib kernel:argument_buffers

Provenance: written for this test from the Metal Shading Language specification (argument buffers, `[[id(n)]]`
members) and Apple's documentation of argument buffers (Tier 2: an argument buffer's layout is that of its structure,
`gpuAddress` and `gpuResourceID` may be written into it directly, `useResource` declares what it reaches). The
metadata (`air.indirect_buffer`, `air.struct_type_info` with `air.indirect_argument` entries) and the member load
forms follow what Metal's compiler gives for MSL written for this purpose. The x86sim project's notes (x86sim
2fbce8da, its translator metal2vulkan 1b5fc208) were read as a hint that pointer members are plain addresses and
texture members index a heap; no code was taken from them.
