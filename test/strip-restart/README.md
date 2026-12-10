# strip-restart

Metal restarts line and triangle strips at the all-ones index of an indexed draw: `0xFFFF` for 16-bit indices and
`0xFFFFFFFF` for 32-bit ones ([Metal Shading Language Specification](https://developer.apple.com/metal/Metal-Shading-Language-Specification.pdf),
"primitive restart"; [drawIndexedPrimitives](https://developer.apple.com/documentation/metal/mtlrendercommandencoder/drawindexedprimitives(type:indexcount:indextype:indexbuffer:indexbufferoffset:))).
Vulkan restarts only when `primitiveRestartEnable` is set
([VkPipelineInputAssemblyStateCreateInfo](https://docs.vulkan.org/refpages/latest/refpages/source/VkPipelineInputAssemblyStateCreateInfo.html)).

The test renders two quads into a 40x20 offscreen texture as one indexed triangle strip, `0 1 2 3 <restart> 4 5 6 7`,
with 16-bit and with 32-bit indices, and checks that both quads are filled and the gap between them is not. The vertex
function places vertex `4q+c` at corner `c` of quad `q`, and any index above 7 at a corner of a third quad just right of
the target, so an all-ones index that is drawn as an ordinary vertex makes the triangles that reach it cross the gap. A line strip, `0 1 <restart> 4 5`, must draw the two
bottom edges without the line that would join them.

`strip.spv` is generated from the independently authored `strip.metal`:

```sh
mslc -o strip.spv --validate strip.metal
spirv-val --target-env vulkan1.2 strip.spv
```

```sh
cmake -S . -B build -DENABLE_TESTS=ON
cmake --build build --target indium-test-strip-restart --parallel 4
ctest --test-dir build -R '^strip-restart$' --output-on-failure
```

No window system is required. Without a Vulkan device, exits 77 (CTest skip).
