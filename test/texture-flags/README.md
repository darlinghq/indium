# texture-flags

Tests `FunctionReflection::textureFlags`: the per-draw push constant block that says which texture arguments of a
function are unbound (`is_null_texture`) and which textures it writes are sRGB (written encoded, because an sRGB
texture that shaders write is an image of its UNORM sibling format).

`texture-flags.spv` is committed so that the test does not depend on what mslc emits on the day it runs. It was
produced from `texture-flags.metal` with the mslc of darlinghq/mslc#182:

```sh
mslc --reflect texture-flags.reflect.json -o texture-flags.spv -V texture-flags.metal
```

`texture-flags.reflect.json` is what that produced; the test builds the same reflection by hand.
