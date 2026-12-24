# air-framebuffer-fetch

A fragment function that reads the colour already in its colour attachment at its pixel: an argument of kind
`air.render_target` in AIR, `[[color(0)]]` in the Metal Shading Language. Iridium declares it as a Vulkan input
attachment (a `SubpassData` image read at the fragment's own position), which Indium already binds for fetching
modules from other sources (see `test/framebuffer-fetch`).

The test draws over a 16x16 RGBA8 target that the pass loads, red on the left half and blue on the right; the
function returns the fetched colour with red and green swapped, so the left half must turn green and the right half
stay blue. A second draw in the same pass must read what the first wrote and turn the left half red again.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/air-framebuffer-fetch.ll` is hand-written AIR, and the .metallib wraps it in
the MTLB container Iridium reads:

    llvm-as-19 shadersrc/air-framebuffer-fetch.ll -o air-framebuffer-fetch.air
    ../air-ops/make-metallib.py air-framebuffer-fetch.air air-framebuffer-fetch.metallib vertex:cover fragment:swap

The colour attachment input is described in the Metal Shading Language specification (the `color(m)` attribute
for fragment function inputs).
