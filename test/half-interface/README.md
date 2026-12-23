# half-interface

Metal lets a vertex function pass `half` varyings to a fragment function and a fragment function return `half`
colors. Iridium declares every 16-bit float stage interface variable as the 32-bit float type with the same number of
components and converts the value where it is stored or loaded. Both sides of a varying are widened, so the stages
still match, and a 32-bit color output fills a 16-bit float attachment just as well. Some Vulkan drivers fail to
compile fragment shaders with 16-bit interface variables (lavapipe aborted in LLVM instruction selection).

The check translates an authored vertex function with a `half2` varying and a fragment function with a `half2`
no_perspective input, a `half` input and a `half4` color. It validates both modules for Vulkan 1.3, expects no Input or
Output variable of a 16-bit float type, the conversions at the interface, and the input's interpolation decoration.
