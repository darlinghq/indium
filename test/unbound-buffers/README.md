# unbound-buffers

A compute kernel reads its buffer argument and writes the value to a texture. The first dispatch binds only the
texture, so no buffer is bound for the stage at all; the second binds the buffer too.

Buffers reach a shader through the addresses in its address block, a uniform buffer at descriptor binding 0. The
block used to be written only when at least one buffer was bound for the stage, so a stage with no buffers kept a
descriptor that was never written. That is undefined in Vulkan; lavapipe read the addresses through a null pointer
and the process died with SIGSEGV in the shader. With the block always written, the unbound argument points at the
device's zero-filled fallback buffer and reads 0.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/unbound-buffers.ll` is hand-written AIR, and `unbound-buffers.metallib`
wraps it in the MTLB container Iridium reads:

    llvm-as-19 shadersrc/unbound-buffers.ll -o unbound-buffers.air
    ../air-ops/make-metallib.py unbound-buffers.air unbound-buffers.metallib kernel:read_unbound_buffer
