# storage-as-words

Kernels that reach the storage of an object in a way its type cannot express:

- `read_parts` and `write_parts` read and replace the bytes and halves of a vector through a union, with an index
  that is only known at run time; `swap_longs` does the same with 64-bit parts;
- `read_tables` indexes constant tables whose rows are not filled. The compiler gives the contents of such a table the
  type of a structure, while the code indexes it as the array it is;
- `read_before` reads bytes at negative offsets from an element whose index is only known at run time.

SPIR-V variables have no address, so Iridium declares these objects as arrays of 32-bit words and takes the parts from
them (`StorageAsWords` in `src/iridium/air.cpp`). Without that, translating the library fails with "getelementptr
descends into a non-aggregate type".

`expected.h` computes the same results in C++ from the same bytes, as the Metal Shading Language specification defines
them, and the test compares every byte.

## Provenance of the .metallib

Apple's `metal` (32023.883, macOS 26.7.3) made it from `shadersrc/storage-as-words.metal`:

    xcrun metal -O2 -std=metal3.0 -mmacosx-version-min=13.0 storage-as-words.metal -o storage-as-words.metallib
