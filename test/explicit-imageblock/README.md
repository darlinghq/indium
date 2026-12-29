<!-- Copyright (C) 2026 Lubos Dolezel -->

The `ibshared` and `ibtypes` metallibs are from the supplied project-owned Metal
sources. CTest validates their translations and runs both kernels on Vulkan.
The first compares every buffer element and texel in a 16×8 grid, and the second
checks packed pixel values against CPU expectations.

Configure with `MSLC_EXECUTABLE` pointing to mslc and `IMAGEBLOCK_LLVM_AS` pointing
to llvm-as for the LLVM version used by Iridium to enable `explicit-imageblock-forms`.
The supplied slice forms check compiler acceptance and have uninitialized cells.
`run-forms.py` adds per-cell values and a barrier on both sides. It assembles the
modified fixture IR on the host. The generated metallibs are synthetic fixtures.
It also exercises the remaining pixel data types with the same ABI and checks the
diagnostics for indirect member selection and multisampled destinations.

The padding expectation follows the ordinary texture convention of zero for
missing color channels and one for missing alpha. The Metal Shading Language
specification's pixel storage and conversion rules are in Table 2.6 and Chapter 8.
