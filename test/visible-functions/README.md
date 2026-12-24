# visible-functions

Kernels that call [[visible]] functions (Metal Shading Language specification, "Visible Functions" and "Visible
Function Tables"; MTLVisibleFunctionTable, MTLFunctionHandle and MTLLinkedFunctions in the Metal API):

- `table_call`: each thread calls the function its entry of a function table names (`table[id](id + 1)`);
- `pointer_choice`: a call through the address of a visible function chosen in the kernel with a `select`;
- `direct_and_void`: a direct call of a visible function, and a call through a table entry of a function that returns
  nothing and writes through a device pointer;
- `external_call`: a direct call of a visible function of another library, which the pipeline has to link;
- `local_table`: a call through a function address kept in a local array (one element read from a table).

A visible function has a module of its own in a library. `visible-functions.metallib` has the five kernels (one
module, `shadersrc/kernels.ll`) and the visible functions `twice`, `negate` and `store_sum` (a module each);
`other.metallib` has no entry function, only the visible functions `add_ten`, which calls `other_zero` of its own
library. A direct call of a visible function that a module does not define calls a declaration named after the
function with the suffix `.MTL_VISIBLE_FN_REF`. The function table is passed as a buffer of 8-byte function
addresses.

Iridium links the visible functions a kernel reaches into its module and turns a call through an address into a
choice between the candidate functions of the call's type, by their function table values
(`Iridium::visibleFunctionAddress`), which is what a table entry holds for a function. A local variable that keeps
function addresses keeps these numbers instead. The library's own translation has its visible functions as the
candidates; a compute pipeline that links visible functions of other libraries translates the kernel again with them
(`Iridium::translateLinked`).

The test checks what the kernels write through tables made by the pipelines, which functions a pipeline gives a
handle for, and that a pipeline is refused when it does not link a function the kernel calls directly, when a linked
function is not a visible function and when its function is a visible function.

## Provenance of the .metallib files

No Metal compiler was used. The modules in `shadersrc` are hand-written AIR, and the .metallib files wrap them in
the MTLB container Iridium reads:

    for m in kernels twice negate store-sum add-ten other-zero; do llvm-as-19 shadersrc/$m.ll -o $m.air; done
    ../air-ops/make-metallib.py kernels.air visible-functions.metallib kernel:table_call kernel:pointer_choice \
        kernel:direct_and_void kernel:external_call kernel:local_table visible:twice=twice.air visible:negate=negate.air \
        visible:store_sum=store-sum.air
    ../air-ops/make-metallib.py add-ten.air other.metallib visible:add_ten visible:other_zero=other-zero.air

The function type of a visible function in the library's function list (4) is the one
[MetalLibraryArchive](https://github.com/YuAo/MetalLibraryArchive) describes. The `.MTL_VISIBLE_FN_REF` suffix and
the table passed as a device buffer are what Iridium's own error messages showed for shader libraries of the iOS
Simulator runtime fed to it as opaque input (calls to functions of that name with no body, and loads of a called
address from a buffer argument); nothing of those libraries was read otherwise.
