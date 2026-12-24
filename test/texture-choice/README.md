# texture-choice

Compute kernels that choose at run time which texture, or which local array, to read:

- `select_texture`: a `select` between two texture arguments, then a read of the one chosen;
- `phi_texture`: the same choice made by branches that meet in a `phi`, then a read and a width query;
- `null_texture`: a `select` between a texture argument and the null texture (`air.get_null_texture_2d`, Metal's
  default-constructed texture), then `is_null_texture` of it, of an unset texture argument and of a set one, and a
  read of the chosen one;
- `local_choice`: a `phi` of pointers into two local arrays and a `select` of the arrays themselves, each read
  through.

SPIR-V can neither choose between images or samplers nor between pointers to variables (without the
`VariablePointers` capability), so Iridium moves the choice into the uses: each read is made of every texture and the
results are chosen, and a phi becomes a choice made where it was. The null texture has no texels: it reads as zero,
has a size of zero and `is_null_texture` is true for it. Indium binds a null descriptor (`VK_EXT_robustness2`
`nullDescriptor`) for a texture the application did not set, which Vulkan defines to read as zero; the test
checks on each driver that its size is zero too, which `is_null_texture` relies on.

Each kernel runs with the choice 0 and 1, and the test compares the floats it wrote with what
`shadersrc/texture-choice.ll` says.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/texture-choice.ll` is hand-written AIR, and the .metallib wraps it in the
MTLB container Iridium reads:

    llvm-as-19 shadersrc/texture-choice.ll -o texture-choice.air
    ../air-ops/make-metallib.py texture-choice.air texture-choice.metallib kernel:select_texture kernel:phi_texture kernel:null_texture kernel:local_choice

`is_null_texture` and the null texture are described in the Metal Shading Language specification; the null
descriptor in the Vulkan specification's `VK_EXT_robustness2` chapter.
