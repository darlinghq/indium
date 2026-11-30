# a8unorm-write

An A8Unorm texture is written by shaders and rendered to like any other format. It has only an alpha channel,
so the alpha that a kernel writes (`float4(r, g, b, a)`) or a fragment returns is the stored byte, a render
target clears to the alpha of the clear colour, blends with the alpha factors and is written when the colour
write mask has its alpha bit.

`a8.spv` is mslc's output for `a8.metal` next to it:

    mslc -o a8.spv a8.metal

On a device without VK_FORMAT_A8_UNORM_KHR (VK_KHR_maintenance5, or the format has no features, as on Apple M1 with the
Borealis driver) A8Unorm is stored as R8 and read through a swizzle. A render target is made as an R8 attachment: the
pipeline moves the fragment's alpha into the red (OutputClamp::alphaToRed), the alpha blend equation and the alpha bit of
the write mask become the color ones for the red channel, and the clear color's alpha is the red of the clear value. The
render checks therefore run on every device. A shader's write to the texture has no such step and is refused there, so the
kernel check runs only where the native format exists.

Skips (prints SKIP, exits 0) when there is no Vulkan device.
