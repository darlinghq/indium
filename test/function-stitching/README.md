<!-- Copyright (C) 2026 Lubos Dolezel -->

# Function stitching

The GPU test loads the supplied `stitch-3.0.metallib` and `stitch-3.2.metallib`
compiled from `shadersrc/stitch.metal`. It links stitched graphs into compute
and render pipelines, calls a stitched graph through a visible function table,
and checks the resulting buffers and color. The graphs exercise argument
order, shared nodes, void returns, control dependencies and a constant buffer.

`settings.metallib` adds the caller for the settings example and a fragment
caller. Its AIR was written for this test and assembled with LLVM.

```sh
llvm-as-19 shadersrc/settings.ll -o settings.air
python3 ../air-ops/make-metallib.py settings.air settings.metallib \
  kernel:callSettings vertex:cover fragment:stitchedColor
```
