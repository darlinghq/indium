# argument-encoder

A function of an mslc library reports its argument buffers (`Function::argumentBuffers()`), makes an
`ArgumentEncoder` for them, and the encoder records what is set at which `[[id]]`. A reflection that cannot
describe the function is refused. `mslc-reflection.hpp` reads mslc's reflection JSON the way the embedding layer
would; indium itself takes values (`LibraryReflection`), not a document.

`args.spv` and `args.reflect.json` are `args.metal` compiled by mslc, see `CMakeLists.txt` for the command. Needs a
device, like the other tests, and skips without one.
