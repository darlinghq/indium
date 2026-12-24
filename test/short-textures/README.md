# short-textures

A kernel that reads a `texture2d<ushort>`, samples a `texture2d<short>`, reads and writes a
`texture2d<ushort, access::read_write>`, and writes `texture2d<ushort>` and `texture2d<short>` textures. Vulkan
images only have 32-bit integer sampled types, so Iridium binds these textures as uint and int images and converts
each texel between 16 and 32 bits. The test checks the values that come out, including ones with the top bit set and
16-bit wrap-around in the kernel.

`short-textures.metallib` is built from the hand-written `shadersrc/short-textures.ll`:

    llvm-as-19 shadersrc/short-textures.ll -o short-textures.air
    ../air-ops/make-metallib.py short-textures.air short-textures.metallib kernel:convert16

Provenance: the kernel is written for this test from the Metal Shading Language specification's description of
`read`, `sample` and `write` on textures of `short` and `ushort`. The AIR call forms follow the other hand-written
tests in this directory; the suffixes of the intrinsic names are not read by Iridium.
