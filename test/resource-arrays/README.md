# resource-arrays

`array<texture2d<float>, N> images [[texture(n)]]` as an argument of a function takes the texture indices `n` to
`n + N - 1`, and `array<sampler, N>` the sampler indices in the same way (Metal Shading Language specification, arrays of
textures and samplers and resource attributes). AIR passes a pointer to an array of N handles, whose elements the function
loads. Iridium declares one binding of N descriptors, and Indium writes the texture or sampler of each index to it.

The functions sample, read and write elements at constant indices and at indices only known at run time, in a kernel and
in a fragment function where neighbouring pixels use different elements, with other textures before and after the array.
They cover arrays of 1, 4 and 31 textures and 2 and 16 samplers, including a texture array in the vertex stage.
They also cover an element that nothing is bound to, a level chosen at run time, elements of an sRGB format next to
others (at texture indices on both sides of 32, where the per-draw flags continue in another word), and a local copy
of two arrays in a structure, which is what is left of a helper function that takes such a structure by value.

Set `INDIUM_TEST_VALIDATION` to run with the validation layers. Skips (prints SKIP, exits 0) when there is no Vulkan
device.

## Provenance of the .metallib

No Metal compiler was used for it. `shadersrc/resource-arrays.ll` is hand-written AIR; the form of the arguments and their
descriptions follows what the Metal compiler gives for a small source of our own with such arguments.

    llvm-as shadersrc/resource-arrays.ll -o resource-arrays.air
    ../air-ops/make-metallib.py resource-arrays.air resource-arrays.metallib kernel:sample_elements kernel:read_elements \
        kernel:write_element kernel:write_last kernel:write_level kernel:sampler_elements kernel:copied_elements \
        kernel:large_elements kernel:large_sampler_elements vertex:cover vertex:cover_array fragment:columns
