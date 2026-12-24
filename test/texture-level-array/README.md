# texture-level-array

A kernel that reads a writable texture at a level only known when it runs, writes it at the next level, and asks for
the number of levels and the size of the level it read. Iridium binds such a texture as an array of storage images,
one per level, and the test checks that each of those operations picks the right element of the array.

`texture-level-array.metallib` is built from the hand-written `shadersrc/texture-level-array.ll`:

    llvm-as-19 shadersrc/texture-level-array.ll -o texture-level-array.air
    ../air-ops/make-metallib.py texture-level-array.air texture-level-array.metallib kernel:halve

Provenance: the kernel is written for this test from the Metal Shading Language specification's description of
`read`, `write`, `get_width`, `get_height` and `get_num_mip_levels` on `texture2d<float, access::read_write>`.
