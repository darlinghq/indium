# srgb-shader-write

A shader that writes a texture of an sRGB pixel format gives linear values, and the texture stores them encoded (Metal
Shading Language specification, texture write functions and the conversion rules for sRGB textures). Vulkan has no
storage image of an sRGB format, so the shader writes a view in the UNORM format with the same layout and encodes the
values itself, when the per-draw texture flags say that the bound texture is an sRGB one (`texture-flags` tests those
flags for modules that come with a reflection).

The functions here are AIR, which Iridium translates: kernels that write a texture, a level of it chosen when the
kernel runs, and a view of one level, and a fragment function. A chain of levels, each written from the one before,
keeps its colour; when the values are not encoded every level is darker than the one before. Textures of a format that
is not sRGB, and views of an sRGB texture as such a format, store the values as they are.

Set `INDIUM_TEST_VALIDATION` to run with the validation layers. Skips (prints SKIP, exits 0) when there is no Vulkan
device.

## Provenance of the .metallib

No Metal compiler was used. `shadersrc/srgb-shader-write.ll` is hand-written AIR:

    llvm-as shadersrc/srgb-shader-write.ll -o srgb-shader-write.air
    ../air-ops/make-metallib.py srgb-shader-write.air srgb-shader-write.metallib kernel:fill kernel:fill_half \
        kernel:fill_level kernel:halve vertex:cover fragment:fill_fragment
